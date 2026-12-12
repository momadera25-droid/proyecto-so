#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include "raylib.h"
#include "kernel.h"

/* ============================================================================
 * MODULO: gui_mmu.c (BONUS OPCIONAL - INTERFAZ GRÁFICA CON RAYLIB)
 * RESPONSABILIDAD:
 *   - Despliega una ventana interactiva en tiempo real (1220x760) para
 *     visualizar los 8 marcos físicos de RAM (64 KB / 8 KB c/u) coloreados
 *     por proceso, el conjunto residente (máx. 3 marcos/proceso) y el flujo
 *     cronológico de Page Hits, Page Faults y Reemplazos (FIFO / LRU).
 *   - Corre en su propio hilo POSIX bajo demanda (comando 'gui') sin bloquear
 *     ni alterar la CLI ni el planificador.
 *   - Lee una copia atómica (MMUSnapshot) bajo sistema_mutex en cada frame.
 * ============================================================================
 */

// Estado del hilo gráfico protegido por mutex interno
static pthread_mutex_t gui_ctrl_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_t gui_thread;
static int gui_activa = 0;
static int gui_hilo_creado = 0;
static volatile int gui_solicitar_cierre = 0;

// Paleta de colores coherente (Dark Slate + UCAB Navy + acentos semánticos)
static const Color COL_BG           = {  11,  18,  32, 255 }; // #0B1220 Fondo principal
static const Color COL_HEADER       = {  13,  36,  66, 255 }; // #0D2442 Azul marino UCAB
static const Color COL_CARD         = {  18,  28,  48, 255 }; // #121C30 Tarjetas elevadas
static const Color COL_CARD_FREE    = {  15,  23,  40, 255 }; // #0F1728 Marco libre
static const Color COL_BORDER       = {  34,  50,  80, 255 }; // #223250 Borde sutil
static const Color COL_BORDER_FREE  = {  45,  62,  94, 255 }; // #2D3E5E Borde marco libre
static const Color COL_TEXT_MAIN    = { 241, 245, 249, 255 }; // #F1F5F9 Texto principal
static const Color COL_TEXT_MUTED   = { 148, 163, 184, 255 }; // #94A3B8 Texto secundario
static const Color COL_TEXT_DIM     = { 100, 116, 139, 255 }; // #64748B Texto tenue
static const Color COL_ACCENT       = {  56, 189, 248, 255 }; // #38BDF8 Acento celeste
static const Color COL_HIT          = {  16, 185, 129, 255 }; // #10B981 Esmeralda (Hit / Running)
static const Color COL_HIT_BG       = {   6,  78,  59, 255 }; // #064E3B Fondo badge Hit
static const Color COL_FAULT        = { 245, 158,  11, 255 }; // #F59E0B Ámbar (Fault / Paused)
static const Color COL_FAULT_BG     = {  69,  26,   3, 255 }; // #451A03 Fondo badge Fault
static const Color COL_REPL         = { 239,  68,  68, 255 }; // #EF4444 Coral rojo (Reemplazo)
static const Color COL_REPL_BG      = {  69,  10,  10, 255 }; // #450A0A Fondo badge Reemplazo
static const Color COL_BTN          = {  24,  56,  98, 255 }; // #183862 Botón base
static const Color COL_BTN_HOVER    = {  34,  78, 134, 255 }; // #224E86 Botón hover

// Paleta diferenciada y armónica por PID (cicla por PID)
static const Color PID_PALETTE[6] = {
    {  59, 130, 246, 255 }, // PID 1: Royal Blue  #3B82F6
    {  16, 185, 129, 255 }, // PID 2: Emerald     #10B981
    { 245, 158,  11, 255 }, // PID 3: Amber       #F59E0B
    { 168,  85, 247, 255 }, // PID 4: Violet      #A855F7
    { 236,  72, 153, 255 }, // PID 5: Rose        #EC4899
    {   6, 182, 212, 255 }  // PID 6: Cyan        #06B6D4
};

static Color color_para_pid(int pid) {
    if (pid <= 0) return COL_TEXT_DIM;
    return PID_PALETTE[(pid - 1) % 6];
}

static const char* texto_estado(EstadoProceso st) {
    switch (st) {
        case ESTADO_NEW:        return "NEW";
        case ESTADO_READY:      return "READY";
        case ESTADO_RUNNING:    return "RUNNING";
        case ESTADO_WAITING:    return "WAITING";
        case ESTADO_TERMINATED: return "DONE";
        default:                return "?";
    }
}

static Color color_estado(EstadoProceso st) {
    switch (st) {
        case ESTADO_RUNNING:    return COL_HIT;
        case ESTADO_READY:      return COL_ACCENT;
        case ESTADO_NEW:        return COL_FAULT;
        case ESTADO_TERMINATED: return COL_TEXT_DIM;
        default:                return COL_TEXT_MUTED;
    }
}

// Carga de fuente nítida del sistema con fallback a la fuente por defecto de Raylib
static Font cargar_fuente_ui(int bold, int* es_personalizada) {
    const char* rutas_reg[] = {
        "C:\\Windows\\Fonts\\segoeui.ttf",
        "C:\\Windows\\Fonts\\arial.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        NULL
    };
    const char* rutas_bold[] = {
        "C:\\Windows\\Fonts\\segoeuib.ttf",
        "C:\\Windows\\Fonts\\arialbd.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        NULL
    };
    const char** lista = bold ? rutas_bold : rutas_reg;

    for (int i = 0; lista[i] != NULL; i++) {
        if (FileExists(lista[i])) {
            Font f = LoadFontEx(lista[i], 32, NULL, 256);
            if (f.texture.id > 0) {
                SetTextureFilter(f.texture, TEXTURE_FILTER_BILINEAR);
                *es_personalizada = 1;
                return f;
            }
        }
    }
    *es_personalizada = 0;
    return GetFontDefault();
}

static void draw_txt(Font font, const char* txt, float x, float y, float size, Color col) {
    DrawTextEx(font, txt, (Vector2){ x, y }, size, 0.5f, col);
}

static int draw_button(Font font, Rectangle rect, const char* label, Color accent, int activo) {
    Vector2 mouse = GetMousePosition();
    int hover = CheckCollisionPointRec(mouse, rect);
    int clicked = hover && IsMouseButtonPressed(MOUSE_BUTTON_LEFT);

    Color bg = hover ? COL_BTN_HOVER : (activo ? (Color){ accent.r / 4, accent.g / 4, accent.b / 4, 255 } : COL_BTN);
    Color border = hover ? accent : (Color){ accent.r, accent.g, accent.b, 170 };

    DrawRectangleRounded(rect, 0.25f, 8, bg);
    DrawRectangleRoundedLinesEx(rect, 0.25f, 8, 1.3f, border);

    Vector2 sz = MeasureTextEx(font, label, 15.0f, 0.5f);
    draw_txt(font, label,
             rect.x + (rect.width - sz.x) * 0.5f,
             rect.y + (rect.height - sz.y) * 0.5f,
             15.0f, COL_TEXT_MAIN);

    return clicked;
}

/* ============================================================================
 * HILO GRÁFICO PRINCIPAL (RAYLIB)
 * ============================================================================
 */
static void* gui_thread_func(void* arg) {
    (void)arg;

    SetTraceLogLevel(LOG_NONE);
    SetConfigFlags(FLAG_MSAA_4X_HINT);

    const int W = 1220;
    const int H = 760;
    InitWindow(W, H, "UCAB · Simulador de Kernel — Monitor MMU en Vivo (Fase II)");
    SetTargetFPS(30);

    int custom_reg = 0, custom_bold = 0;
    Font f_reg = cargar_fuente_ui(0, &custom_reg);
    Font f_bold = cargar_fuente_ui(1, &custom_bold);

    MMUSnapshot snap;
    memset(&snap, 0, sizeof(snap));

    while (!WindowShouldClose() && !gui_solicitar_cierre && !sim_exit) {
        // 1. Atajos de teclado interactivos (ESPACIO = Start/Pause, R = FIFO/LRU)
        int toggle_run = IsKeyPressed(KEY_SPACE);
        int toggle_repl = IsKeyPressed(KEY_R);

        // 2. Capturar snapshot atómico bajo sistema_mutex
        pthread_mutex_lock(&sistema_mutex);
        if (toggle_run) {
            sim_running = !sim_running;
        }
        if (toggle_repl) {
            PoliticaReemplazo actual = mmu_get_politica();
            mmu_set_politica((actual == REPL_FIFO) ? "LRU" : "FIFO");
        }
        mmu_obtener_snapshot(&snap);
        pthread_mutex_unlock(&sistema_mutex);

        // Calcular métricas derivadas
        int ocupados = 0;
        for (int i = 0; i < TOTAL_MARCOS; i++) {
            if (snap.marcos[i].ocupado) ocupados++;
        }
        float pct_ram = ((float)ocupados / (float)TOTAL_MARCOS) * 100.0f;
        float pct_hits = (snap.total_referencias > 0)
                             ? ((float)snap.total_hits / (float)snap.total_referencias) * 100.0f
                             : 0.0f;
        float pct_faults = (snap.total_referencias > 0)
                               ? ((float)snap.total_faults / (float)snap.total_referencias) * 100.0f
                               : 0.0f;

        BeginDrawing();
        ClearBackground(COL_BG);

        // ====================================================================
        // BARRA SUPERIOR (HEADER UCAB + CONTROLES EN VIVO)
        // ====================================================================
        DrawRectangle(0, 0, W, 74, COL_HEADER);
        DrawLine(0, 74, W, 74, (Color){ 56, 189, 248, 90 });

        // Franja decorativa izquierda
        DrawRectangle(0, 0, 6, 74, COL_ACCENT);

        draw_txt(f_bold, "SIMULADOR DE KERNEL · MONITOR MMU EN VIVO", 24, 15, 21, COL_TEXT_MAIN);
        draw_txt(f_reg, "UCAB Sistemas Operativos (Fase II)  |  RAM 64 KB (8 Marcos x 8 KB)  |  Conjunto Residente: 3 Marcos",
                 24, 43, 14, COL_TEXT_MUTED);

        // Badge de estado (RUNNING / PAUSED)
        Rectangle pill_st = { 660, 21, 108, 32 };
        Color st_col = snap.sim_running ? COL_HIT : COL_FAULT;
        Color st_bg = snap.sim_running ? COL_HIT_BG : COL_FAULT_BG;
        DrawRectangleRounded(pill_st, 0.45f, 8, st_bg);
        DrawRectangleRoundedLinesEx(pill_st, 0.45f, 8, 1.2f, st_col);
        DrawCircle(678, 37, 5, st_col);
        draw_txt(f_bold, snap.sim_running ? "RUNNING" : "PAUSED", 690, 29, 15, st_col);

        // Badge de reloj (Tick)
        char buf_tick[48];
        snprintf(buf_tick, sizeof(buf_tick), "TICK: %d", snap.clock_ticks);
        Rectangle pill_tk = { 780, 21, 108, 32 };
        DrawRectangleRounded(pill_tk, 0.45f, 8, COL_CARD);
        DrawRectangleRoundedLinesEx(pill_tk, 0.45f, 8, 1.0f, COL_BORDER);
        draw_txt(f_bold, buf_tick, 796, 29, 15, COL_ACCENT);

        // Botones interactivos (Start/Pause y FIFO/LRU)
        Rectangle btn_run = { 904, 20, 134, 34 };
        if (draw_button(f_bold, btn_run, snap.sim_running ? "PAUSAR" : "INICIAR",
                        snap.sim_running ? COL_FAULT : COL_HIT, 1)) {
            pthread_mutex_lock(&sistema_mutex);
            sim_running = !sim_running;
            pthread_mutex_unlock(&sistema_mutex);
        }

        char buf_pol_btn[32];
        snprintf(buf_pol_btn, sizeof(buf_pol_btn), "POL: %s",
                 (snap.politica == REPL_FIFO) ? "FIFO" : "LRU");
        Rectangle btn_pol = { 1050, 20, 146, 34 };
        if (draw_button(f_bold, btn_pol, buf_pol_btn, COL_ACCENT, 0)) {
            pthread_mutex_lock(&sistema_mutex);
            mmu_set_politica((snap.politica == REPL_FIFO) ? "LRU" : "FIFO");
            pthread_mutex_unlock(&sistema_mutex);
        }

        // ====================================================================
        // COLUMNA IZQUIERDA: RAM FÍSICA (8 MARCOS) + PROCESOS ACTIVOS
        // ====================================================================
        float left_x = 24.0f;
        float left_w = 754.0f;

        // Tarjeta contenedora de RAM
        Rectangle ram_panel = { left_x, 92, left_w, 376 };
        DrawRectangleRounded(ram_panel, 0.03f, 8, COL_CARD);
        DrawRectangleRoundedLinesEx(ram_panel, 0.03f, 8, 1.0f, COL_BORDER);

        draw_txt(f_bold, "MAPA DE MEMORIA PRINCIPAL (RAM FISICA)", left_x + 18, 106, 17, COL_TEXT_MAIN);

        char buf_sched[96];
        if (snap.algoritmo_cpu == PLANIF_RR) {
            snprintf(buf_sched, sizeof(buf_sched), "Planificador: RR (q=%d)  |  CPU: %s",
                     snap.rr_quantum, snap.running_nombre);
        } else {
            snprintf(buf_sched, sizeof(buf_sched), "Planificador: SRTF  |  CPU: %s",
                     snap.running_nombre);
        }
        draw_txt(f_reg, buf_sched, left_x + 18, 129, 14, COL_TEXT_MUTED);

        // Barra de ocupación de RAM
        char buf_occ[64];
        snprintf(buf_occ, sizeof(buf_occ), "Marcos Ocupados: %d / %d (%.1f%%)",
                 ocupados, TOTAL_MARCOS, pct_ram);
        draw_txt(f_bold, buf_occ, left_x + left_w - 255, 108, 15, COL_ACCENT);

        Rectangle bar_bg = { left_x + left_w - 255, 132, 236, 10 };
        DrawRectangleRounded(bar_bg, 0.5f, 6, COL_BG);
        if (ocupados > 0) {
            Rectangle bar_fg = { bar_bg.x, bar_bg.y, bar_bg.width * (pct_ram / 100.0f), bar_bg.height };
            Color bar_col = (ocupados == TOTAL_MARCOS) ? COL_REPL : ((ocupados >= 6) ? COL_FAULT : COL_ACCENT);
            DrawRectangleRounded(bar_fg, 0.5f, 6, bar_col);
        }

        // Cuadrícula 2x4 de los 8 Marcos Físicos (Marco 00 .. Marco 07)
        float card_w = 169.0f;
        float card_h = 136.0f;
        float gap_x = 14.0f;
        float gap_y = 16.0f;
        float grid_x = left_x + 18.0f;
        float grid_y = 160.0f;

        for (int i = 0; i < TOTAL_MARCOS; i++) {
            int col_idx = i % 4;
            int row_idx = i / 4;
            float cx = grid_x + col_idx * (card_w + gap_x);
            float cy = grid_y + row_idx * (card_h + gap_y);
            Rectangle fc = { cx, cy, card_w, card_h };

            MarcoRAM m = snap.marcos[i];
            int es_reciente = (i == snap.ultimo_marco_accedido && m.ocupado);

            if (m.ocupado) {
                Color pcol = color_para_pid(m.pid);
                DrawRectangleRounded(fc, 0.10f, 8, (Color){ 22, 34, 58, 255 });
                DrawRectangleRoundedLinesEx(fc, 0.10f, 8, es_reciente ? 2.4f : 1.2f,
                                            es_reciente ? COL_ACCENT : pcol);
                // Barra superior de color del PID
                DrawRectangleRounded((Rectangle){ cx + 1, cy + 1, card_w - 2, 7 }, 0.5f, 6, pcol);

                char buf_m[24];
                snprintf(buf_m, sizeof(buf_m), "MARCO %02d", i);
                draw_txt(f_bold, buf_m, cx + 12, cy + 15, 13, COL_TEXT_MUTED);

                // Etiqueta 8 KB
                draw_txt(f_reg, "8 KB", cx + card_w - 42, cy + 15, 12, COL_TEXT_DIM);

                // PID y Página
                char buf_pp[40];
                snprintf(buf_pp, sizeof(buf_pp), "PID %d · Pag %d", m.pid, m.num_pagina);
                draw_txt(f_bold, buf_pp, cx + 12, cy + 42, 19, pcol);

                // Nombre del proceso
                draw_txt(f_reg, snap.nombres_marcos[i], cx + 12, cy + 70, 14, COL_TEXT_MAIN);

                // Metadatos FIFO / LRU
                DrawLine((int)(cx + 10), (int)(cy + 98), (int)(cx + card_w - 10), (int)(cy + 98), COL_BORDER);
                char buf_meta[48];
                snprintf(buf_meta, sizeof(buf_meta), "Carga: T%d  |  Uso: T%d",
                         m.tick_carga, m.tick_ultimo_uso);
                draw_txt(f_reg, buf_meta, cx + 12, cy + 107, 13, COL_TEXT_MUTED);
            } else {
                DrawRectangleRounded(fc, 0.10f, 8, COL_CARD_FREE);
                DrawRectangleRoundedLinesEx(fc, 0.10f, 8, 1.0f, COL_BORDER_FREE);

                char buf_m[24];
                snprintf(buf_m, sizeof(buf_m), "MARCO %02d", i);
                draw_txt(f_bold, buf_m, cx + 12, cy + 15, 13, COL_TEXT_DIM);
                draw_txt(f_reg, "8 KB", cx + card_w - 42, cy + 15, 12, COL_TEXT_DIM);

                draw_txt(f_bold, "[ FREE ]", cx + 45, cy + 54, 19, COL_TEXT_DIM);
                draw_txt(f_reg, "Disponible", cx + 51, cy + 84, 13, (Color){ 71, 85, 105, 255 });
            }
        }

        // ====================================================================
        // PANEL INFERIOR IZQUIERDO: PROCESOS Y CONJUNTO RESIDENTE (0..3)
        // ====================================================================
        Rectangle proc_panel = { left_x, 484, left_w, 224 };
        DrawRectangleRounded(proc_panel, 0.03f, 8, COL_CARD);
        DrawRectangleRoundedLinesEx(proc_panel, 0.03f, 8, 1.0f, COL_BORDER);

        draw_txt(f_bold, "PROCESOS REGISTRADOS EN MMU Y CONJUNTO RESIDENTE (MAX 3 MARCOS)",
                 left_x + 18, 498, 15, COL_TEXT_MAIN);

        // Encabezados de tabla
        float th_y = 526.0f;
        DrawRectangle((int)(left_x + 14), (int)th_y, (int)(left_w - 28), 24, (Color){ 15, 26, 46, 255 });
        draw_txt(f_bold, "PID",         left_x + 36,  th_y + 4, 13, COL_TEXT_MUTED);
        draw_txt(f_bold, "PROCESO",     left_x + 86,  th_y + 4, 13, COL_TEXT_MUTED);
        draw_txt(f_bold, "ESTADO",      left_x + 230, th_y + 4, 13, COL_TEXT_MUTED);
        draw_txt(f_bold, "TAMANO",      left_x + 332, th_y + 4, 13, COL_TEXT_MUTED);
        draw_txt(f_bold, "PAGINAS",     left_x + 422, th_y + 4, 13, COL_TEXT_MUTED);
        draw_txt(f_bold, "BURST REST.", left_x + 506, th_y + 4, 13, COL_TEXT_MUTED);
        draw_txt(f_bold, "RESIDENTE",   left_x + 612, th_y + 4, 13, COL_TEXT_MUTED);

        if (snap.num_procesos == 0) {
            draw_txt(f_reg, "Sin procesos registrados. Usa 'create' o 'load prueba_mem.txt' en la CLI.",
                     left_x + 24, 574, 15, COL_TEXT_DIM);
        } else {
            int max_vis = (snap.num_procesos > 5) ? 5 : snap.num_procesos;
            for (int p = 0; p < max_vis; p++) {
                ProcesoResumenGUI pr = snap.procesos[p];
                float ry = 556.0f + p * 29.0f;
                Color pcol = color_para_pid(pr.pid);

                if (p % 2 == 1) {
                    DrawRectangle((int)(left_x + 14), (int)(ry - 2), (int)(left_w - 28), 26,
                                  (Color){ 15, 24, 42, 255 });
                }

                DrawCircle((int)(left_x + 26), (int)(ry + 9), 5, pcol);

                char b_pid[16], b_tam[20], b_pag[16], b_rem[24], b_res[16];
                snprintf(b_pid, sizeof(b_pid), "%d", pr.pid);
                snprintf(b_tam, sizeof(b_tam), "%d KB", pr.tam_kb);
                snprintf(b_pag, sizeof(b_pag), "%d", pr.total_paginas);
                snprintf(b_rem, sizeof(b_rem), "%d / %d", pr.tiempo_restante, pr.burst_time);
                snprintf(b_res, sizeof(b_res), "%d/3", pr.marcos_asignados);

                draw_txt(f_bold, b_pid, left_x + 38, ry + 2, 14, COL_TEXT_MAIN);
                draw_txt(f_reg, pr.nombre, left_x + 86, ry + 2, 14, COL_TEXT_MAIN);
                draw_txt(f_bold, texto_estado(pr.estado), left_x + 230, ry + 2, 13, color_estado(pr.estado));
                draw_txt(f_reg, b_tam, left_x + 332, ry + 2, 14, COL_TEXT_MUTED);
                draw_txt(f_reg, b_pag, left_x + 440, ry + 2, 14, COL_TEXT_MUTED);
                draw_txt(f_reg, b_rem, left_x + 516, ry + 2, 14, COL_TEXT_MUTED);

                // Indicador visual de 3 ranuras del conjunto residente
                for (int s = 0; s < MAX_MARCOS_PROCESO; s++) {
                    Rectangle slot = { left_x + 612 + s * 22.0f, ry + 3, 16, 13 };
                    if (s < pr.marcos_asignados) {
                        DrawRectangleRounded(slot, 0.25f, 4, pcol);
                    } else {
                        DrawRectangleRounded(slot, 0.25f, 4, COL_BG);
                        DrawRectangleRoundedLinesEx(slot, 0.25f, 4, 1.0f, COL_BORDER_FREE);
                    }
                }
                draw_txt(f_bold, b_res, left_x + 686, ry + 2, 13, COL_TEXT_MUTED);
            }
        }

        // ====================================================================
        // COLUMNA DERECHA: KPIs + HISTORIAL DE EVENTOS EN VIVO
        // ====================================================================
        float right_x = 796.0f;
        float right_w = 400.0f;

        // 4 tarjetas KPI (2x2)
        float kpi_w = (right_w - 12.0f) * 0.5f;
        float kpi_h = 68.0f;

        struct { const char* lbl; char val[32]; Color col; } kpis[4];
        kpis[0].lbl = "TOTAL REFERENCIAS";
        snprintf(kpis[0].val, sizeof(kpis[0].val), "%d", snap.total_referencias);
        kpis[0].col = COL_ACCENT;

        kpis[1].lbl = "PAGE HITS";
        snprintf(kpis[1].val, sizeof(kpis[1].val), "%d (%.1f%%)", snap.total_hits, pct_hits);
        kpis[1].col = COL_HIT;

        kpis[2].lbl = "PAGE FAULTS";
        snprintf(kpis[2].val, sizeof(kpis[2].val), "%d (%.1f%%)", snap.total_faults, pct_faults);
        kpis[2].col = COL_FAULT;

        kpis[3].lbl = "REEMPLAZOS";
        snprintf(kpis[3].val, sizeof(kpis[3].val), "%d", snap.total_reemplazos);
        kpis[3].col = COL_REPL;

        for (int k = 0; k < 4; k++) {
            float kx = right_x + (k % 2) * (kpi_w + 12.0f);
            float ky = 92.0f + (k / 2) * (kpi_h + 12.0f);
            Rectangle kr = { kx, ky, kpi_w, kpi_h };
            DrawRectangleRounded(kr, 0.10f, 8, COL_CARD);
            DrawRectangleRoundedLinesEx(kr, 0.10f, 8, 1.0f, COL_BORDER);
            DrawRectangleRounded((Rectangle){ kx + 1, ky + 10, 4, kpi_h - 20 }, 0.5f, 4, kpis[k].col);
            draw_txt(f_bold, kpis[k].lbl, kx + 14, ky + 11, 12, COL_TEXT_MUTED);
            draw_txt(f_bold, kpis[k].val, kx + 14, ky + 32, 22, kpis[k].col);
        }

        // Panel de eventos de memoria en vivo
        Rectangle ev_panel = { right_x, 252, right_w, 456 };
        DrawRectangleRounded(ev_panel, 0.03f, 8, COL_CARD);
        DrawRectangleRoundedLinesEx(ev_panel, 0.03f, 8, 1.0f, COL_BORDER);

        draw_txt(f_bold, "EVENTOS DE MEMORIA EN VIVO", right_x + 16, 266, 16, COL_TEXT_MAIN);
        draw_txt(f_reg, "Mas recientes arriba", right_x + right_w - 134, 268, 13, COL_TEXT_DIM);
        DrawLine((int)(right_x + 14), 292, (int)(right_x + right_w - 14), 292, COL_BORDER);

        if (snap.num_eventos == 0) {
            draw_txt(f_reg, "Esperando accesos a memoria...", right_x + 18, 314, 15, COL_TEXT_DIM);
            draw_txt(f_reg, "Ejecuta 'start' o pulsa ESPACIO.", right_x + 18, 338, 14, COL_TEXT_DIM);
        } else {
            int max_ev = (snap.num_eventos > 8) ? 8 : snap.num_eventos;
            for (int e = 0; e < max_ev; e++) {
                EventoMemoria ev = snap.eventos_recientes[e];
                float ey = 302.0f + e * 49.0f;
                Rectangle er = { right_x + 14, ey, right_w - 28, 43 };

                Color badge_col = ev.es_hit ? COL_HIT : (ev.hubo_reemplazo ? COL_REPL : COL_FAULT);
                Color badge_bg  = ev.es_hit ? COL_HIT_BG : (ev.hubo_reemplazo ? COL_REPL_BG : COL_FAULT_BG);
                const char* badge_txt = ev.es_hit ? "HIT" : (ev.hubo_reemplazo ? "REEMP" : "FAULT");

                DrawRectangleRounded(er, 0.14f, 6, (Color){ 15, 24, 42, 255 });
                DrawRectangleRounded((Rectangle){ er.x + 1, er.y + 4, 4, er.height - 8 }, 0.5f, 4, badge_col);

                // Línea 1: [T#] PID X (Nombre) -> Pag Y
                char l1[96];
                snprintf(l1, sizeof(l1), "[T%d] PID %d (%s) -> Pag %d",
                         ev.tick, ev.pid, ev.nombre_proc, ev.pagina_solicitada);
                draw_txt(f_bold, l1, er.x + 12, er.y + 5, 14, COL_TEXT_MAIN);

                // Badge derecho
                Rectangle br = { er.x + er.width - 66, er.y + 5, 58, 18 };
                DrawRectangleRounded(br, 0.4f, 6, badge_bg);
                draw_txt(f_bold, badge_txt, br.x + (ev.es_hit ? 17 : 8), br.y + 2, 12, badge_col);

                // Línea 2: detalle del marco o víctima
                char l2[96];
                if (ev.es_hit) {
                    snprintf(l2, sizeof(l2), "Acierto en Marco %02d", ev.marco_asignado);
                } else if (ev.hubo_reemplazo) {
                    const char* pol = (ev.politica == REPL_FIFO) ? "FIFO" : "LRU";
                    snprintf(l2, sizeof(l2), "%s: Sale Pag %d -> Marco %02d",
                             pol, ev.pagina_victima, ev.marco_asignado);
                } else if (ev.marco_asignado >= 0) {
                    snprintf(l2, sizeof(l2), "Asignado Marco %02d (libre)", ev.marco_asignado);
                } else {
                    snprintf(l2, sizeof(l2), "RAM global llena (sin marco libre)");
                }
                draw_txt(f_reg, l2, er.x + 12, er.y + 23, 13, COL_TEXT_MUTED);
            }
        }

        // ====================================================================
        // BARRA INFERIOR (FOOTER DE ATAJOS)
        // ====================================================================
        DrawRectangle(0, H - 34, W, 34, (Color){ 10, 16, 28, 255 });
        DrawLine(0, H - 34, W, H - 34, COL_BORDER);
        draw_txt(f_reg, "[ESPACIO] Iniciar / Pausar   |   [R] Cambiar FIFO / LRU   |   [ESC] Cerrar ventana GUI (la CLI sigue activa)",
                 24, H - 25, 13, COL_TEXT_DIM);

        EndDrawing();
    }

    if (custom_reg) UnloadFont(f_reg);
    if (custom_bold) UnloadFont(f_bold);
    CloseWindow();

    pthread_mutex_lock(&gui_ctrl_mutex);
    gui_activa = 0;
    pthread_mutex_unlock(&gui_ctrl_mutex);

    return NULL;
}

/* ============================================================================
 * API PÚBLICA DEL MÓDULO GUI
 * ============================================================================
 */
int gui_esta_activa(void) {
    pthread_mutex_lock(&gui_ctrl_mutex);
    int estado = gui_activa;
    pthread_mutex_unlock(&gui_ctrl_mutex);
    return estado;
}

int gui_iniciar(void) {
    pthread_mutex_lock(&gui_ctrl_mutex);
    if (gui_activa) {
        pthread_mutex_unlock(&gui_ctrl_mutex);
        return 0; // Ya está abierta
    }
    if (gui_hilo_creado) {
        // Reapear hilo anterior si la ventana fue cerrada manualmente por el usuario
        pthread_mutex_unlock(&gui_ctrl_mutex);
        pthread_join(gui_thread, NULL);
        pthread_mutex_lock(&gui_ctrl_mutex);
        gui_hilo_creado = 0;
    }

    gui_solicitar_cierre = 0;
    gui_activa = 1;
    if (pthread_create(&gui_thread, NULL, gui_thread_func, NULL) != 0) {
        gui_activa = 0;
        pthread_mutex_unlock(&gui_ctrl_mutex);
        return -1;
    }
    gui_hilo_creado = 1;
    pthread_mutex_unlock(&gui_ctrl_mutex);
    return 1;
}

void gui_detener(void) {
    pthread_mutex_lock(&gui_ctrl_mutex);
    int creado = gui_hilo_creado;
    gui_solicitar_cierre = 1;
    pthread_mutex_unlock(&gui_ctrl_mutex);

    if (creado) {
        pthread_join(gui_thread, NULL);
        pthread_mutex_lock(&gui_ctrl_mutex);
        gui_hilo_creado = 0;
        gui_activa = 0;
        pthread_mutex_unlock(&gui_ctrl_mutex);
    }
}
