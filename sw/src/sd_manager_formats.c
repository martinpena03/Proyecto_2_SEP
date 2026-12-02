/*
 * sd_manager_formats.c - Formatos de archivo de la microSD (SD_Manager, AC7).
 *
 * Proyecto 2 IEE2463 (SEP). Autores: grupo Sep Hero.
 * Fuente: ayudantía "Guardar y leer datos en la microSD" (AC7, 02-11-2026): lectura
 *   línea a línea con strtok() y sscanf() como Records_Cargar() (lámina 30) y escritura
 *   con snprintf() como Records_Guardar() (lámina 31); formatos e implementación propios
 *   (docs/MANUAL_IMPLEMENTACION.md §10.3).
 *
 * Portable (solo libc: string.h, y stdio.h para sscanf y snprintf; sin printf): se prueba
 * en el PC (tests/test_logic.c, test_formats). La lectura y escritura física de la
 * tarjeta está en sd_manager.c (xilffs).
 *
 * strtok() modifica el texto que recorre (pone '\0' en cada separador) y los charts
 * embebidos son const: por eso los parsers copian primero el texto a g_txt, un buffer
 * estático con '\0' al final (f_read no lo agrega). strtok() no es reentrante: los
 * parsers se llaman solo desde main, nunca desde una ISR.
 *
 * SONGn.SHC (texto ASCII; '#' inicia un comentario):
 *     NAME=Oda a la Alegria
 *     BPM=120
 *     # t_ms lane(0=IZQ 1=ARRIBA 2=ABAJO 3=DER) freq_hz dur_ms
 *     3000 0 1319 450
 *
 * RECORDS.TXT: hasta 5 líneas "NNN puntaje" con NNN en [A-Z0-9]{3}.
 */
#include <stdio.h>
#include <string.h>
#include "interfaces.h"

/* Códigos de error de song_parse. */
#define SONG_ERR_LINE   (-1)   /* línea que no es NAME=, BPM= ni 4 enteros */
#define SONG_ERR_ORDER  (-2)   /* t_ms decreciente                          */
#define SONG_ERR_FULL   (-3)   /* más notas que el pool                     */
#define SONG_ERR_LANE   (-4)   /* carril fuera de 0..3                      */
#define SONG_ERR_EMPTY  (-5)   /* sin notas                                 */
#define SONG_ERR_DUR    (-6)   /* duración 0                                */
#define SONG_ERR_SIZE   (-7)   /* archivo más grande que TXT_MAX            */

#define TXT_MAX   16384u       /* mismo tamaño que el buffer de archivo de sd_manager.c */
#define SEPS      "\r\n"       /* separadores de strtok: una línea por token (\n y \r\n) */

static char g_txt[TXT_MAX + 1u];   /* copia modificable del texto, terminada en '\0' */

/* Copia buf[0..len) a g_txt y agrega el '\0' que strtok necesita. */
static char *txt_copy(const char *buf, u32 len)
{
    memcpy(g_txt, buf, len);
    g_txt[len] = '\0';
    return g_txt;
}

/* Salta espacios y tabulaciones al comienzo de una línea. */
static char *skip_spaces(char *s)
{
    while (*s == ' ' || *s == '\t') s++;
    return s;
}

/* Interpreta un chart. Llena song (nombre, bpm, n, chart = pool) y las notas en pool.
 * Devuelve la cantidad de notas (> 0) o un código SONG_ERR_* (< 0). */
int song_parse(const char *buf, u32 len, Song *song, Note *pool, u16 max)
{
    char *linea;
    u16 n = 0;
    u32 last_t = 0;

    if (buf == NULL || song == NULL || pool == NULL) return SONG_ERR_LINE;
    memset(song->name, 0, sizeof(song->name));
    song->name[0] = '?';
    song->bpm   = 120;
    song->n     = 0;
    song->chart = pool;
    if (len > TXT_MAX) return SONG_ERR_SIZE;

    /* strtok salta los separadores seguidos: las líneas vacías no llegan como token. */
    for (linea = strtok(txt_copy(buf, len), SEPS); linea != NULL; linea = strtok(NULL, SEPS)) {
        unsigned long t, lane, f, d;
        char resto[2];                   /* primer carácter tras los 4 números ("#..." ok) */
        int k;

        linea = skip_spaces(linea);
        if (*linea == '\0' || *linea == '#') continue;          /* vacía o comentario */

        if (strncmp(linea, "NAME=", 5) == 0) {
            size_t m = strlen(linea + 5);
            while (m > 0u && (linea[5 + m - 1u] == ' ' || linea[5 + m - 1u] == '\t')) m--;
            if (m > sizeof(song->name) - 1u) m = sizeof(song->name) - 1u;
            memcpy(song->name, linea + 5, m);
            song->name[m] = '\0';
        } else if (strncmp(linea, "BPM=", 4) == 0) {
            unsigned long v;
            if (sscanf(linea + 4, "%lu %1s", &v, resto) != 1 || v == 0u || v > 999u) return SONG_ERR_LINE;
            song->bpm = (u16)v;
        } else {
            /* Nota: 4 enteros; detrás solo puede venir un comentario. */
            k = sscanf(linea, "%lu %lu %lu %lu %1s", &t, &lane, &f, &d, resto);
            if (k < 4 || (k == 5 && resto[0] != '#')) return SONG_ERR_LINE;
            if (lane >= N_LANES)                       return SONG_ERR_LANE;
            if (d == 0u || d > 0xFFFFu || f > 0xFFFFu) return SONG_ERR_DUR;
            if (t < last_t)                            return SONG_ERR_ORDER;
            if (n >= max)                              return SONG_ERR_FULL;
            pool[n].t_ms = (u32)t;
            pool[n].lane = (Lane)lane;
            pool[n].freq = (u16)f;
            pool[n].dur  = (u16)d;
            last_t = (u32)t;
            n++;
        }
    }
    if (n == 0u) return SONG_ERR_EMPTY;
    song->n = n;
    return (int)n;
}

/* Inserta (name, score) en la tabla ordenada de mayor a menor. Devuelve la posición
 * en que quedó, o -1 si no entra al top (tabla llena y puntaje no supera al último). */
int records_insert(Record *r, u8 *n, const char *name, u32 score)
{
    u8 pos, i;
    if (r == NULL || n == NULL || name == NULL) return -1;
    pos = 0;
    while (pos < *n && r[pos].score >= score) pos++;   /* empate: queda después */
    if (pos >= MAX_RECORDS) return -1;
    if (*n < MAX_RECORDS) (*n)++;
    for (i = (u8)(*n - 1u); i > pos; i--) r[i] = r[i - 1u];   /* desplaza hacia abajo */
    for (i = 0; i < 3u; i++) r[pos].name[i] = name[i];
    r[pos].name[3] = '\0';
    r[pos].score = score;
    return (int)pos;
}

static int is_name_char(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

/* Interpreta RECORDS.TXT como Records_Cargar() de la AC7: strtok separa las líneas y
 * sscanf("%3s %lu") lee iniciales y puntaje. Ignora las líneas inválidas (comentarios,
 * iniciales que no son 3 caracteres A-Z/0-9, basura al final) y deja la tabla ordenada.
 * Devuelve la cantidad de récords (0..max). */
int records_parse(const char *buf, u32 len, Record *r, u8 max)
{
    char *linea;
    u8 n = 0;

    if (buf == NULL || r == NULL) return 0;
    if (max > MAX_RECORDS) max = (u8)MAX_RECORDS;
    if (len > TXT_MAX) len = TXT_MAX;                      /* RECORDS.TXT mide ~100 B */
    for (linea = strtok(txt_copy(buf, len), SEPS); linea != NULL; linea = strtok(NULL, SEPS)) {
        char nombre[4];                  /* %3s: a lo más 3 letras + '\0' (no desborda) */
        char resto[2];
        unsigned long p;
        if (sscanf(linea, "%3s %lu %1s", nombre, &p, resto) != 2) continue;
        if (strlen(nombre) != 3u || !is_name_char(nombre[0]) ||
            !is_name_char(nombre[1]) || !is_name_char(nombre[2])) continue;
        (void)records_insert(r, &n, nombre, (u32)p);
    }
    (void)max;
    return (int)n;
}

/* Suma a *used lo que escribió snprintf, sin pasarse del buffer: si el texto no cupo,
 * snprintf devuelve el largo que habría tenido y deja el buffer lleno hasta max - 1. */
static void add_used(u32 *used, int k, u32 max)
{
    if (k < 0) return;                                   /* error de formato: no suma */
    if ((u32)k >= max - *used) *used = max - 1u;         /* truncado */
    else                       *used += (u32)k;
}

/* Serializa la tabla como Records_Guardar() de la AC7 (lámina 31): una línea
 * "NNN puntaje" por récord con snprintf. Devuelve la cantidad de bytes escritos, sin el
 * '\0' final (que snprintf sí deja en el buffer); usa a lo más max - 1 bytes. */
u32 records_format(const Record *r, u8 n, char *buf, u32 max)
{
    u32 used = 0;
    u8 i;

    if (r == NULL || buf == NULL || max == 0u) return 0;
    add_used(&used, snprintf(buf, max, "# SEP HERO records v1\n"), max);
    for (i = 0; i < n && used < max - 1u; i++) {
        add_used(&used, snprintf(buf + used, max - used, "%s %lu\n",
                                 r[i].name, (unsigned long)r[i].score), max);
    }
    return used;
}
