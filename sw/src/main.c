/*
 * main.c - Punto de entrada de Sep Hero, VERSION AVANCE: inicialización y bucle principal.
 *
 * Proyecto 2 IEE2463 (SEP). Autores: grupo Sep Hero.
 * Fuente: diseño propio (docs/MANUAL_IMPLEMENTACION.md §9.6). El orden de inicialización
 *   de ADC / I2C sigue el main.c del Proyecto_Base_Booster (LAB10).
 *
 * Todo se muestra por la UART, con los LEDs LD0..LD3 y en el LCD (menús y pista de 4
 * carriles, screen_manager.c); el joystick genera los golpes en PLAY, mueve el cursor en
 * los menús y cada flecha se imprime por consola.
 *   AO2: interrupciones de axi_timer_0/1 y del sensor de temperatura: el DRDY del TMP006
 *        llega a axi_gpio_1 (GIC 64) y se imprime la temperatura al llegar a
 *        TEMP_ALERT_C (29 °C, hw.h); si hay partida, vuelve al menú (UI_TEMP_ALERT). Además, el acelerómetro se lee en la ISR de timer1
 *        ("Movimiento detectado") y el OPT3001 se revisa cada 200 ms ("Mucha luz").
 *   AO3: IP propio debouncer_axi (botones + LEDs del modo claro), configurado por UART
 *        con debouncer_init(Debouncer *, const DebCfg *).
 *   AC1: máquina de estados; cada estado se anuncia por consola.
 *   AC6: melodías del menú y de cada nivel en el buzzer (TTC0). Parte en silencio;
 *        JOY_SEL la enciende o la apaga.
 *   AC7: canciones y récords en la microSD (sd_manager.c) con respaldo embebido.
 * PLAY imprime "Juego iniciado" y una cuenta regresiva de 20 s antes de pasar a GAMEOVER.
 */
#include "xparameters.h"
#include "xil_printf.h"
#include "xgpio.h"
#include "hw.h"
#include "lib/platform.h"
#include "lib/LCD_Driver.h"
#include "lib/LCD_GUI.h"
#include "lib/ADC.h"
#include "lib/I2C.h"

#define OPT_LO_LUX  40u     /* bajo esto: poca luz -> modo oscuro */
#define OPT_HI_LUX  80u     /* sobre esto: mucha luz -> modo claro */

static GameCtx ctx;         /* global: ~7 KB, fuera del stack */

/* Imprime el resultado de un paso de inicialización. */
static void report(const char *what, int code)
{
    if (code == 0) xil_printf("[INIT] %s OK\r\n", what);
    else           xil_printf("[INIT] %s FALLO (%d)\r\n", what, code);
}

/* Inicializa el hardware del avance. El GIC va al final para que ninguna interrupción
 * corra con un periférico sin inicializar. */
static void init_all(GameCtx *c)
{
    static const Opt3001Cfg optcfg = { OPT_LO_LUX, OPT_HI_LUX };
    int r, r_iic;

    init_platform();
    r = audio_hw_init();                             /* lo primero: buzzer en silencio */
    xil_printf("\r\n=== SEP HERO :: AVANCE === %s %s  (mudo=%d)\r\n", __DATE__, __TIME__, audio_is_muted());
    report("buzzer TTC0", r);

    /* LCD: GPIO de RS/RST + SPI + secuencia del ST7735S (driver del curso). Queda en negro;
     * solo se usa para la flecha del nivel Demo. */
    r = (XGpio_Initialize(&gpio0, XPAR_AXI_GPIO_0_DEVICE_ID) == XST_SUCCESS) ? 0 : -1;
    if (r == 0) r = (XSpi_Init(&SpiInstance, SPI_DEVICE_ID) == XST_SUCCESS) ? 0 : -2;
    if (r == 0) {
        LCD_Init(SCAN_DIR_DFT);
        lcd_fast_init();
        lcd_fill(0, 0, LCD_W, LCD_H, 0x0000);
    }
    report("LCD", r);

    /* ADC SPI: joystick (centro) y acelerómetro (calibración en reposo). */
    r = (init_adc(&SpiInstance1, SPI_DEVICE_ID_1) == XST_SUCCESS) ? 0 : -1;
    report("ADC SPI", r);
    report("joystick (centro)", input_init());
    report("acelerometro", sensors_acc_init());

    /* I2C + sensores de luz y temperatura. Sin sensor de luz el tema queda fijo en
     * oscuro. axi_gpio_1 va antes del TMP006 para buscar en qué pin llega su DRDY; si no
     * aparece, no hay interrupción de temperatura (AO2). */
    report("GPIO SENS_INT", gpio1_init());
    r_iic = (init_IIC() == XST_SUCCESS) ? 0 : -1;
    report("I2C", r_iic);
    r = (r_iic == 0) ? opt3001_init(&optcfg) : -1;
    report("OPT3001", r);
    theme_init(r == 0, &optcfg);
    r = (r_iic == 0) ? tmp006_init() : -1;
    report("TMP006", r);
    g_tmp_bit = (r == 0) ? tmp006_detect_drdy(SENS_BIT_NONE) : SENS_BIT_NONE;

    /* IP propio con la configuración por defecto (se cambia desde CONFIG por la UART). */
    debcfg_default(&c->cfg);
    report("IP Debouncer_IP", fsm_apply_cfg(c, &c->cfg));

    buzzer_init(&c->bz, 50);
    report("timers + GIC", isr_init(c));
}

/* AO2: el acelerómetro no tiene pin de interrupción (salida analógica). La detección
 * corre dentro de la ISR de axi_timer_1 (sensors_acc_sample, cada 10 ms) y aquí solo se
 * imprime el aviso, porque la UART no se usa dentro de una interrupción. */
static void motion_task(void)
{
    static u32 seen;
    u32 n = sensors_motion_count();
    if (n != seen) {
        seen = n;
        xil_printf("\r\n*** [AO2] Movimiento detectado *** #%d  |a|-1g = %d mg (umbral %d mg)  fuente: ISR axi_timer_1\r\n",
                   (int)n, (int)sensors_last_motion_mg(), (int)ctx.cfg.umbral_shake);
    }
}

/* AO2 / AO3: aviso por consola de cada interrupción de Debouncer_IP (irq_deb, GIC 63).
 * La ISR cuenta las pulsaciones ya filtradas (g_btn_cnt) y aquí se imprimen. */
static void btn_task(void)
{
    static const char *const NAME[3] = { "S1 -> OK", "S2 -> atras / pausa", "JOY_SEL -> musica ON/OFF" };
    static u8 seen[3];
    int i;
    for (i = 0; i < 3; i++) {
        u8 n = g_btn_cnt[i];
        if (n != seen[i]) {
            seen[i] = n;
            xil_printf("\r\n*** [IRQ] Debouncer_IP (GIC 63): %s *** irq #%d\r\n", NAME[i], (int)g_irq_cnt[2]);
        }
    }
}

int main(void)
{
    init_all(&ctx);
    xil_printf("\r\n--- AVANCE: AO2 (timers + interrupcion del TMP006), AO3 (Debouncer_IP + LEDs del modo claro),\r\n"
               "    AC1 (maquina de estados por consola) ---\r\n"
               "    Temperatura: DRDY en %s, a los %d C se avisa y la partida vuelve al menu. Luz: oscuro < %d lux, claro > %d lux.\r\n"
               "    Botones: S1 = OK, S2 = atras, JOY_SEL = musica ON/OFF (parte en OFF). 'h' = ayuda.\r\n"
               "    PLAY dura 20 s con la melodia del nivel, la pista en el LCD y cuenta regresiva por consola.\r\n",
               sens_cand_name(g_tmp_bit), TEMP_ALERT_C, OPT_LO_LUX, OPT_HI_LUX);
    fsm_start(&ctx);                             /* canciones embebidas y estado INIT */

    while (1) {
        temp_task();                             /* TMP006 por I2C tras su DRDY (AO2) */
        theme_task();                            /* OPT3001 por I2C cada 200 ms       */
        motion_task();                           /* aviso del acelerómetro (AO2)      */
        btn_task();                              /* aviso de los botones (irq_deb)    */
        audio_user_mute_task();                  /* JOY_SEL: música ON / OFF          */
        console_poll(&ctx);                      /* teclado del PC                    */
        if (frame_flag) {                        /* cada 30 ms (axi_timer_1)          */
            UiEvent ev;
            frame_flag = 0;
            if (temp_alert_req) {                /* alarma del TMP006: prioridad      */
                temp_alert_req = 0;
                ev = UI_TEMP_ALERT;
            } else {
                ev = ui_pop();
                if (ev == UI_NONE) ev = console_pop_event();
            }
            fsm_step(&ctx, ev);
            render_frame(&ctx);
            console_frame(&ctx);
        }
    }
    return 0;
}
