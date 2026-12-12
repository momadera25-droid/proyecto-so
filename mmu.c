#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "kernel.h"

/* ============================================================================
 * MODULO: mmu.c
 * RESPONSABILIDAD:
 *   - Simula la Unidad de Gestión de Memoria (MMU) basada en Paginación Bajo
 *     Demanda y Reemplazo Local de páginas.
 *   - Modela la Memoria Principal (RAM) de 64 KB dividida en 8 marcos de 8 KB.
 *   - Administra Tablas de Páginas independientes desacopladas del PCB y
 *     vinculadas lógicamente por el PID de cada proceso.
 *   - Genera automáticamente la secuencia aleatoria de referencias de longitud
 *     igual al burst_time del proceso al momento de su registro.
 *   - Ejecuta los algoritmos de reemplazo FIFO (First-In, First-Out) y
 *     LRU (Least Recently Used) respetando el conjunto residente fijo de 3
 *     marcos por proceso.
 *   - Registra el historial cronológico de Page Hits, Page Faults y Reemplazos
 *     para su inspección desde la CLI (mem, pagetable, pagefaults).
 *
 * NOTA DE SINCRONIZACIÓN:
 *   - Todas las funciones de este módulo asumen que el hilo invocador (Hilo
 *     Motor de CPU o Hilo CLI) ya posee adquirido el mutex global sistema_mutex.
 * ============================================================================
 */

// Estado interno encapsulado de la MMU
static MarcoRAM ram_marcos[TOTAL_MARCOS];
static PageTable* lista_pagetables = NULL;
static EventoMemoria* log_head = NULL;
static EventoMemoria* log_tail = NULL;
static PoliticaReemplazo politica_actual = REPL_FIFO;

// Contadores acumulados de rendimiento de memoria
static int total_referencias = 0;
static int total_hits = 0;
static int total_faults = 0;
static int total_reemplazos = 0;
static int semilla_inicializada = 0;

/* ============================================================================
 * FUNCIÓN AUXILIAR: limpiar_marco
 * Reinicia un marco físico de la RAM dejándolo en estado FREE.
 * ============================================================================
 */
static void limpiar_marco(int idx_marco) {
    if (idx_marco < 0 || idx_marco >= TOTAL_MARCOS) return;
    ram_marcos[idx_marco].ocupado = 0;
    ram_marcos[idx_marco].pid = -1;
    ram_marcos[idx_marco].num_pagina = -1;
    ram_marcos[idx_marco].tick_carga = 0;
    ram_marcos[idx_marco].tick_ultimo_uso = 0;
}

/* ============================================================================
 * FUNCIÓN AUXILIAR: buscar_marco_libre
 * Busca secuencialmente el primer marco físico disponible (estado FREE)
 * dentro de los 8 marcos de la RAM global. Retorna su índice o -1 si la RAM
 * está completamente ocupada.
 * ============================================================================
 */
static int buscar_marco_libre(void) {
    for (int i = 0; i < TOTAL_MARCOS; i++) {
        if (!ram_marcos[i].ocupado) {
            return i;
        }
    }
    return -1;
}

/* ============================================================================
 * FUNCIÓN AUXILIAR: seleccionar_victima_local
 * Aplica la política de reemplazo activa (FIFO o LRU) únicamente sobre las
 * páginas actualmente residentes (presente == 1) pertenecientes al proceso dado.
 *   - REPL_FIFO: expulsa la página residente con menor tick_carga.
 *   - REPL_LRU : expulsa la página residente con menor tick_ultimo_uso.
 * Retorna el número de página lógica víctima, o -1 si no hay residentes.
 * ============================================================================
 */
static int seleccionar_victima_local(const PageTable* pt) {
    if (!pt || !pt->entradas) return -1;

    int victima = -1;
    int mejor_tick = 0;

    for (int p = 0; p < pt->total_paginas; p++) {
        if (pt->entradas[p].presente == 1) {
            int criterio = (politica_actual == REPL_FIFO)
                               ? pt->entradas[p].tick_carga
                               : pt->entradas[p].tick_ultimo_uso;

            if (victima == -1 || criterio < mejor_tick) {
                victima = p;
                mejor_tick = criterio;
            }
        }
    }
    return victima;
}

/* ============================================================================
 * FUNCIÓN AUXILIAR: registrar_evento_memoria
 * Agrega un evento cronológico (Page Hit, Page Fault o Reemplazo) al historial.
 * ============================================================================
 */
static void registrar_evento_memoria(int tick, int pid, int pag, int es_hit,
                                     int marco, int hubo_reemplazo, int victima) {
    EventoMemoria* ev = (EventoMemoria*)malloc(sizeof(EventoMemoria));
    if (!ev) return;

    PCB* proc = buscar_pcb_global(pid);
    if (proc != NULL) {
        snprintf(ev->nombre_proc, sizeof(ev->nombre_proc), "%s", proc->nombre);
    } else {
        snprintf(ev->nombre_proc, sizeof(ev->nombre_proc), "PID_%d", pid);
    }

    ev->tick = tick;
    ev->pid = pid;
    ev->pagina_solicitada = pag;
    ev->es_hit = es_hit;
    ev->marco_asignado = marco;
    ev->hubo_reemplazo = hubo_reemplazo;
    ev->pagina_victima = victima;
    ev->politica = politica_actual;
    ev->siguiente = NULL;

    if (log_head == NULL) {
        log_head = ev;
        log_tail = ev;
    } else {
        log_tail->siguiente = ev;
        log_tail = ev;
    }
}

/* ============================================================================
 * FUNCIÓN: mmu_init
 * Inicializa la Memoria Física (8 marcos FREE), restablece las listas de tablas
 * y eventos, fija la política inicial en FIFO e inicializa la semilla aleatoria.
 * ============================================================================
 */
void mmu_init(void) {
    for (int i = 0; i < TOTAL_MARCOS; i++) {
        limpiar_marco(i);
    }

    lista_pagetables = NULL;
    log_head = NULL;
    log_tail = NULL;
    politica_actual = REPL_FIFO;

    total_referencias = 0;
    total_hits = 0;
    total_faults = 0;
    total_reemplazos = 0;

    if (!semilla_inicializada) {
        srand((unsigned int)time(NULL));
        semilla_inicializada = 1;
    }
}

/* ============================================================================
 * FUNCIÓN: mmu_destroy
 * Libera toda la memoria dinámica reservada por las Tablas de Páginas, sus
 * secuencias de referencias y el historial de fallos de página.
 * ============================================================================
 */
void mmu_destroy(void) {
    PageTable* pt = lista_pagetables;
    while (pt != NULL) {
        PageTable* sig = pt->siguiente;
        free(pt->entradas);
        free(pt->ref_string);
        free(pt);
        pt = sig;
    }
    lista_pagetables = NULL;

    EventoMemoria* ev = log_head;
    while (ev != NULL) {
        EventoMemoria* sig = ev->siguiente;
        free(ev);
        ev = sig;
    }
    log_head = NULL;
    log_tail = NULL;

    for (int i = 0; i < TOTAL_MARCOS; i++) {
        limpiar_marco(i);
    }
}

/* ============================================================================
 * FUNCIÓN: mmu_buscar_pagetable
 * Localiza en la lista de la MMU la Tabla de Páginas asociada a un PID dado.
 * ============================================================================
 */
PageTable* mmu_buscar_pagetable(int pid) {
    PageTable* cur = lista_pagetables;
    while (cur != NULL) {
        if (cur->pid == pid) {
            return cur;
        }
        cur = cur->siguiente;
    }
    return NULL;
}

/* ============================================================================
 * FUNCIÓN: mmu_registrar_proceso
 * Registra un nuevo proceso en la MMU vinculándolo por PID:
 *   1. Calcula total_paginas = ceil(tam_kb / 8.0).
 *   2. Crea su Tabla de Páginas con todas las entradas en Bit de Presencia = 0.
 *   3. Genera automáticamente su secuencia aleatoria de referencias de longitud
 *      burst_time con valores enteros en el rango [0, total_paginas - 1].
 * ============================================================================
 */
void mmu_registrar_proceso(int pid, int burst_time, int tam_kb) {
    if (pid <= 0 || burst_time <= 0 || tam_kb <= 0) {
        return;
    }

    // Evitar duplicados si el PID ya estuviera registrado
    if (mmu_buscar_pagetable(pid) != NULL) {
        return;
    }

    int total_paginas = (tam_kb + PAGE_SIZE_KB - 1) / PAGE_SIZE_KB;
    if (total_paginas < 1) {
        total_paginas = 1;
    }

    PageTable* pt = (PageTable*)malloc(sizeof(PageTable));
    if (!pt) return;

    pt->entradas = (PageTableEntry*)malloc((size_t)total_paginas * sizeof(PageTableEntry));
    pt->ref_string = (int*)malloc((size_t)burst_time * sizeof(int));
    if (!pt->entradas || !pt->ref_string) {
        free(pt->entradas);
        free(pt->ref_string);
        free(pt);
        return;
    }

    pt->pid = pid;
    pt->tam_kb = tam_kb;
    pt->total_paginas = total_paginas;
    pt->burst_time = burst_time;
    pt->marcos_asignados = 0;
    pt->siguiente = NULL;

    // Inicializar todas las entradas de página como ausentes en RAM (P = 0)
    for (int i = 0; i < total_paginas; i++) {
        pt->entradas[i].marco_fisico = -1;
        pt->entradas[i].presente = 0;
        pt->entradas[i].tick_carga = 0;
        pt->entradas[i].tick_ultimo_uso = 0;
    }

    // Generar secuencia aleatoria de referencias: longitud = burst_time, valores en [0, total_paginas - 1]
    for (int t = 0; t < burst_time; t++) {
        pt->ref_string[t] = rand() % total_paginas;
    }

    // Insertar al final de la lista para preservar orden cronológico de PID
    if (lista_pagetables == NULL) {
        lista_pagetables = pt;
    } else {
        PageTable* tail = lista_pagetables;
        while (tail->siguiente != NULL) {
            tail = tail->siguiente;
        }
        tail->siguiente = pt;
    }
}

/* ============================================================================
 * FUNCIÓN: mmu_acceder_pagina
 * Ejecuta de manera síncrona la consulta y gestión de memoria para 1 tick de
 * CPU del proceso activo antes de descontar su tiempo restante:
 *   - Obtiene pagina_solicitada = ref_string[indice_ref].
 *   - Si P == 1 (Page Hit): contabiliza acierto y actualiza tick_ultimo_uso.
 *   - Si P == 0 (Page Fault):
 *       * Si marcos_asignados < 3: asigna un marco FREE de la RAM global.
 *       * Si marcos_asignados == 3: aplica reemplazo local (FIFO o LRU)
 *         expulsando únicamente una página residente del mismo proceso.
 *
 * NOTA SOBRE clock_tick:
 *   cpu_scheduler.c inicia clock_ticks en 0 para el primer tick ejecutado.
 *   Se usa tick_actual = clock_tick + 1 (1-based) para alinear los reportes
 *   con [Tick 1], [Tick 2]... y distinguir marcas válidas de 0 (no cargada).
 * ============================================================================
 */
void mmu_acceder_pagina(int pid, int indice_ref, int clock_tick) {
    PageTable* pt = mmu_buscar_pagetable(pid);
    if (!pt || indice_ref < 0 || indice_ref >= pt->burst_time) {
        return;
    }

    int tick_actual = (clock_tick >= 0) ? (clock_tick + 1) : 1;
    int pag = pt->ref_string[indice_ref];
    if (pag < 0 || pag >= pt->total_paginas) {
        return;
    }

    total_referencias++;
    PageTableEntry* entrada = &pt->entradas[pag];

    // CASO 1: PAGE HIT (Bit de Presencia P == 1)
    if (entrada->presente == 1) {
        total_hits++;
        entrada->tick_ultimo_uso = tick_actual;
        if (entrada->marco_fisico >= 0 && entrada->marco_fisico < TOTAL_MARCOS) {
            ram_marcos[entrada->marco_fisico].tick_ultimo_uso = tick_actual;
        }
        registrar_evento_memoria(tick_actual, pid, pag, 1, entrada->marco_fisico, 0, -1);
        return;
    }

    // CASO 2: PAGE FAULT (Bit de Presencia P == 0)
    total_faults++;

    // Subcaso 2a: El proceso aún tiene cupo dentro de su conjunto residente fijo (< 3 marcos)
    if (pt->marcos_asignados < MAX_MARCOS_PROCESO) {
        int marco_libre = buscar_marco_libre();
        if (marco_libre != -1) {
            ram_marcos[marco_libre].ocupado = 1;
            ram_marcos[marco_libre].pid = pid;
            ram_marcos[marco_libre].num_pagina = pag;
            ram_marcos[marco_libre].tick_carga = tick_actual;
            ram_marcos[marco_libre].tick_ultimo_uso = tick_actual;

            entrada->marco_fisico = marco_libre;
            entrada->presente = 1;
            entrada->tick_carga = tick_actual;
            entrada->tick_ultimo_uso = tick_actual;
            pt->marcos_asignados++;

            registrar_evento_memoria(tick_actual, pid, pag, 0, marco_libre, 0, -1);
        } else {
            // Contención global: los 8 marcos físicos están ocupados por otros procesos
            registrar_evento_memoria(tick_actual, pid, pag, 0, -1, 0, -1);
        }
        return;
    }

    // Subcaso 2b: Cuota de 3 marcos llena -> Reemplazo Local (FIFO o LRU)
    int victima = seleccionar_victima_local(pt);
    if (victima == -1) {
        return;
    }

    int marco_reciclado = pt->entradas[victima].marco_fisico;

    // Expulsar página víctima (Bit de Presencia pasa a 0)
    pt->entradas[victima].presente = 0;
    pt->entradas[victima].marco_fisico = -1;

    // Cargar nueva página en el marco reciclado (Bit de Presencia pasa a 1)
    entrada->marco_fisico = marco_reciclado;
    entrada->presente = 1;
    entrada->tick_carga = tick_actual;
    entrada->tick_ultimo_uso = tick_actual;

    if (marco_reciclado >= 0 && marco_reciclado < TOTAL_MARCOS) {
        ram_marcos[marco_reciclado].ocupado = 1;
        ram_marcos[marco_reciclado].pid = pid;
        ram_marcos[marco_reciclado].num_pagina = pag;
        ram_marcos[marco_reciclado].tick_carga = tick_actual;
        ram_marcos[marco_reciclado].tick_ultimo_uso = tick_actual;
    }

    total_reemplazos++;
    registrar_evento_memoria(tick_actual, pid, pag, 0, marco_reciclado, 1, victima);
}

/* ============================================================================
 * FUNCIÓN: mmu_liberar_proceso
 * Libera inmediatamente todos los marcos físicos en RAM asociados al PID que
 * acaba de alcanzar ESTADO_TERMINATED, dejándolos en estado FREE.
 * Conserva la Tabla de Páginas y secuencia de referencias para consultas
 * posteriores con 'pagetable <PID>' hasta la destrucción del simulador.
 * ============================================================================
 */
void mmu_liberar_proceso(int pid) {
    for (int i = 0; i < TOTAL_MARCOS; i++) {
        if (ram_marcos[i].ocupado && ram_marcos[i].pid == pid) {
            limpiar_marco(i);
        }
    }

    PageTable* pt = mmu_buscar_pagetable(pid);
    if (pt != NULL) {
        pt->marcos_asignados = 0;
        for (int p = 0; p < pt->total_paginas; p++) {
            pt->entradas[p].presente = 0;
            pt->entradas[p].marco_fisico = -1;
        }
    }
}

/* ============================================================================
 * FUNCIÓN: mmu_set_politica / mmu_get_politica
 * Configura o consulta la política de reemplazo activa ("FIFO" o "LRU").
 * Retorna 1 si el algoritmo es válido y se aplicó, 0 en caso de error.
 * ============================================================================
 */
int mmu_set_politica(const char* algoritmo) {
    if (!algoritmo) return 0;

    if (strcmp(algoritmo, "FIFO") == 0) {
        politica_actual = REPL_FIFO;
        return 1;
    }
    if (strcmp(algoritmo, "LRU") == 0) {
        politica_actual = REPL_LRU;
        return 1;
    }
    return 0;
}

PoliticaReemplazo mmu_get_politica(void) {
    return politica_actual;
}

/* ============================================================================
 * FUNCIÓN: mmu_imprimir_ram
 * Despliega el mapa físico actual de los 8 marcos de RAM (Sección 6 del PDF).
 * ============================================================================
 */
void mmu_imprimir_ram(void) {
    const char* pol_str = (politica_actual == REPL_FIFO) ? "FIFO" : "LRU";
    int ocupados = 0;
    char col_izq[48];
    char col_der[48];

    printf("\n==================================================\n");
    printf("   MAPA DE MEMORIA PRINCIPAL (64 KB / 8 Marcos de 8 KB)\n");
    printf("   Politica de Reemplazo: %s | Conjunto Residente: %d marcos\n",
           pol_str, MAX_MARCOS_PROCESO);
    printf("==================================================\n");

    for (int i = 0; i < 4; i++) {
        int j = i + 4;

        if (ram_marcos[i].ocupado) {
            ocupados++;
            snprintf(col_izq, sizeof(col_izq), "[PID %d - Pag %d]",
                     ram_marcos[i].pid, ram_marcos[i].num_pagina);
        } else {
            snprintf(col_izq, sizeof(col_izq), "[FREE]");
        }

        if (ram_marcos[j].ocupado) {
            ocupados++;
            snprintf(col_der, sizeof(col_der), "[PID %d - Pag %d]",
                     ram_marcos[j].pid, ram_marcos[j].num_pagina);
        } else {
            snprintf(col_der, sizeof(col_der), "[FREE]");
        }

        printf("Marco %02d : %-18s  Marco %02d : %s\n", i, col_izq, j, col_der);
    }

    double porcentaje = ((double)ocupados / TOTAL_MARCOS) * 100.0;
    printf("==================================================\n");
    printf("Marcos Ocupados: %d / %d (%.2f%%)\n\n", ocupados, TOTAL_MARCOS, porcentaje);
}

/* ============================================================================
 * FUNCIÓN: mmu_imprimir_pagetable
 * Despliega la Tabla de Páginas y secuencia generada de un PID dado.
 * Retorna 1 si el PID existe en la MMU, 0 si no fue encontrado.
 * ============================================================================
 */
int mmu_imprimir_pagetable(int pid) {
    PageTable* pt = mmu_buscar_pagetable(pid);
    if (!pt) {
        return 0;
    }

    PCB* proc = buscar_pcb_global(pid);
    const char* nombre = (proc != NULL) ? proc->nombre : "Desconocido";

    printf("\n==================================================\n");
    printf("   TABLA DE PAGINAS - Proceso: %s (PID: %d)\n", nombre, pid);
    printf("   Tamano: %d KB | Total Paginas: %d | Marcos: %d/%d\n",
           pt->tam_kb, pt->total_paginas, pt->marcos_asignados, MAX_MARCOS_PROCESO);
    printf("   Secuencia Generada (%d ticks): [", pt->burst_time);
    for (int t = 0; t < pt->burst_time; t++) {
        printf("%d%s", pt->ref_string[t], (t < pt->burst_time - 1) ? ", " : "");
    }
    printf("]\n");
    printf("==================================================\n");
    printf("Pag. Logica | Marco Fisico | Bit Presencia (P) | Info (Carga/Uso)\n");
    printf("-----------------------------------------------------------------\n");

    for (int p = 0; p < pt->total_paginas; p++) {
        PageTableEntry* e = &pt->entradas[p];
        if (e->presente == 1) {
            if (politica_actual == REPL_LRU) {
                printf("     %-6d |      %-7d |         1         | Ultimo uso: %d (Carga: %d)\n",
                       p, e->marco_fisico, e->tick_ultimo_uso, e->tick_carga);
            } else {
                printf("     %-6d |      %-7d |         1         | Tick carga: %d\n",
                       p, e->marco_fisico, e->tick_carga);
            }
        } else {
            printf("     %-6d |      -       |         0         | No cargada\n", p);
        }
    }
    printf("==================================================\n\n");
    return 1;
}

/* ============================================================================
 * FUNCIÓN: mmu_imprimir_pagefaults
 * Despliega el historial cronológico de Hits, Faults y Reemplazos junto al
 * resumen de métricas de memoria (Sección 6 del PDF).
 * ============================================================================
 */
void mmu_imprimir_pagefaults(void) {
    printf("\nHISTORIAL DE FALLOS DE PAGINA Y REEMPLAZOS:\n");

    if (log_head == NULL) {
        printf("  (Sin accesos a memoria registrados hasta el momento)\n");
    } else {
        EventoMemoria* ev = log_head;
        while (ev != NULL) {
            if (ev->es_hit) {
                printf("[Tick %d] PID %d (%s) -> Ref Pag %d : PAGE HIT   -> En Marco %d\n",
                       ev->tick, ev->pid, ev->nombre_proc, ev->pagina_solicitada,
                       ev->marco_asignado);
            } else if (ev->hubo_reemplazo) {
                const char* pol = (ev->politica == REPL_FIFO) ? "FIFO" : "LRU";
                printf("[Tick %d] PID %d (%s) -> Ref Pag %d : PAGE FAULT (Cuota llena) -> REEMPLAZO\n",
                       ev->tick, ev->pid, ev->nombre_proc, ev->pagina_solicitada);
                printf("         %s: Sale Pag %d (Marco %d), Entra Pag %d\n",
                       pol, ev->pagina_victima, ev->marco_asignado, ev->pagina_solicitada);
            } else if (ev->marco_asignado >= 0) {
                printf("[Tick %d] PID %d (%s) -> Ref Pag %d : PAGE FAULT -> Asignado Marco %d\n",
                       ev->tick, ev->pid, ev->nombre_proc, ev->pagina_solicitada,
                       ev->marco_asignado);
            } else {
                printf("[Tick %d] PID %d (%s) -> Ref Pag %d : PAGE FAULT -> Sin marco libre en RAM global\n",
                       ev->tick, ev->pid, ev->nombre_proc, ev->pagina_solicitada);
            }
            ev = ev->siguiente;
        }
    }

    double pct_hits = (total_referencias > 0)
                          ? (((double)total_hits / total_referencias) * 100.0)
                          : 0.0;
    double pct_faults = (total_referencias > 0)
                            ? (((double)total_faults / total_referencias) * 100.0)
                            : 0.0;

    printf("\nRESUMEN DE MEMORIA:\n");
    printf("- Total Referencias : %d\n", total_referencias);
    printf("- Page Hits         : %d (%.1f%%)\n", total_hits, pct_hits);
    printf("- Page Faults       : %d (%.1f%%)\n", total_faults, pct_faults);
    printf("- Total Reemplazos  : %d\n\n", total_reemplazos);
}

/* ============================================================================
 * FUNCIÓN: mmu_obtener_snapshot
 * Copia de forma atómica (el llamador debe poseer sistema_mutex) el estado
 * actual de la RAM física, métricas, procesos registrados y los últimos
 * GUI_MAX_EVENTOS eventos de memoria para su renderizado en gui_mmu.c.
 * ============================================================================
 */
void mmu_obtener_snapshot(MMUSnapshot* snap) {
    if (!snap) return;
    memset(snap, 0, sizeof(MMUSnapshot));

    // 1. Marcos físicos de RAM y nombre simbólico de su propietario
    for (int i = 0; i < TOTAL_MARCOS; i++) {
        snap->marcos[i] = ram_marcos[i];
        if (ram_marcos[i].ocupado) {
            PCB* p = buscar_pcb_global(ram_marcos[i].pid);
            if (p != NULL) {
                snprintf(snap->nombres_marcos[i], sizeof(snap->nombres_marcos[i]), "%s", p->nombre);
            } else {
                snprintf(snap->nombres_marcos[i], sizeof(snap->nombres_marcos[i]), "PID_%d", ram_marcos[i].pid);
            }
        } else {
            snap->nombres_marcos[i][0] = '\0';
        }
    }

    // 2. Estado general del kernel y contadores de la MMU
    snap->politica = politica_actual;
    snap->algoritmo_cpu = sched_algorithm;
    snap->rr_quantum = rr_quantum;
    snap->clock_ticks = clock_ticks;
    snap->sim_running = sim_running;
    snap->total_referencias = total_referencias;
    snap->total_hits = total_hits;
    snap->total_faults = total_faults;
    snap->total_reemplazos = total_reemplazos;
    snap->ultimo_marco_accedido = -1;
    snap->ultimo_tick_evento = 0;

    if (running_proc != NULL) {
        snap->running_pid = running_proc->pid;
        snprintf(snap->running_nombre, sizeof(snap->running_nombre), "%s", running_proc->nombre);
    } else {
        snap->running_pid = -1;
        snprintf(snap->running_nombre, sizeof(snap->running_nombre), "IDLE");
    }

    // 3. Últimos GUI_MAX_EVENTOS eventos (ordenados del más reciente al más antiguo)
    int total_ev = 0;
    for (EventoMemoria* c = log_head; c != NULL; c = c->siguiente) {
        total_ev++;
    }
    int saltar = (total_ev > GUI_MAX_EVENTOS) ? (total_ev - GUI_MAX_EVENTOS) : 0;
    EventoMemoria* cur_ev = log_head;
    for (int i = 0; i < saltar && cur_ev != NULL; i++) {
        cur_ev = cur_ev->siguiente;
    }

    EventoMemoria tmp_ev[GUI_MAX_EVENTOS];
    int count = 0;
    while (cur_ev != NULL && count < GUI_MAX_EVENTOS) {
        tmp_ev[count] = *cur_ev;
        tmp_ev[count].siguiente = NULL;
        count++;
        cur_ev = cur_ev->siguiente;
    }

    snap->num_eventos = count;
    for (int i = 0; i < count; i++) {
        snap->eventos_recientes[i] = tmp_ev[count - 1 - i];
    }
    if (count > 0) {
        snap->ultimo_marco_accedido = snap->eventos_recientes[0].marco_asignado;
        snap->ultimo_tick_evento = snap->eventos_recientes[0].tick;
    }

    // 4. Resumen de procesos vinculados a tablas de páginas
    PageTable* pt = lista_pagetables;
    int np = 0;
    while (pt != NULL && np < GUI_MAX_PROCESOS) {
        ProcesoResumenGUI* pr = &snap->procesos[np];
        pr->pid = pt->pid;
        pr->tam_kb = pt->tam_kb;
        pr->total_paginas = pt->total_paginas;
        pr->marcos_asignados = pt->marcos_asignados;
        pr->burst_time = pt->burst_time;

        PCB* pcb = buscar_pcb_global(pt->pid);
        if (pcb != NULL) {
            snprintf(pr->nombre, sizeof(pr->nombre), "%s", pcb->nombre);
            pr->estado = pcb->estado;
            pr->tiempo_restante = pcb->tiempo_restante;
        } else {
            snprintf(pr->nombre, sizeof(pr->nombre), "PID_%d", pt->pid);
            pr->estado = ESTADO_TERMINATED;
            pr->tiempo_restante = 0;
        }
        np++;
        pt = pt->siguiente;
    }
    snap->num_procesos = np;
}
