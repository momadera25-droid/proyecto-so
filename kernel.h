#ifndef KERNEL_H
#define KERNEL_H

#include <pthread.h>

/* ============================================================================
 * PROYECTO SISTEMAS OPERATIVOS - FASE I
 * SIMULADOR DE KERNEL Y GESTOR DE PROCESOS (SHELL & SCHEDULING ENGINE)
 * ============================================================================
 * Este archivo cabecera define las estructuras de datos fundamentales del 
 * sistema operativo simulado, incluyendo el Bloque de Control de Proceso (PCB),
 * los estados del ciclo de vida, las políticas de planificación y las variables
 * globales sincronizadas mediante hilos POSIX (pthreads).
 * ============================================================================
 */

// Ciclo de vida de los procesos en el simulador
typedef enum {
    ESTADO_NEW,         // Proceso recién instanciado
    ESTADO_READY,       // Proceso en cola esperando turno en CPU
    ESTADO_RUNNING,     // Proceso actualmente ejecutándose en la CPU simulada
    ESTADO_WAITING,     // Proceso en espera o bloqueado
    ESTADO_TERMINATED   // Proceso que culminó exitosamente toda su ráfaga
} EstadoProceso;

// Algoritmos de planificación admitidos en el simulador
typedef enum {
    PLANIF_RR,          // Round Robin (con quantum)
    PLANIF_SRTF         // Shortest Remaining Time First (Apropiativo)
} AlgoritmoSched;

// Estructura del Process Control Block (PCB)
typedef struct PCB {
    int pid;                    // Identificador único autoincremental
    char nombre[50];            // Nombre simbólico del proceso (ej. Proceso_A)
    int burst_time;             // Ráfaga inicial de CPU asignada (duración total)
    int tiempo_restante;        // Ráfaga pendiente de CPU por consumir
    int prioridad;              // Nivel de prioridad (rango 1 a 5, 3 por defecto)
    EstadoProceso estado;       // Estado actual del ciclo de vida
    
    // Métricas del Sistema Operativo para evaluación matemática
    int arrival_time;           // Momento exacto de llegada al sistema (clock tick)
    int start_time;             // Primer tick en que la CPU le otorgó ejecución (-1 si aún no)
    int completion_time;        // Tick en que culminó la ráfaga (-1 si no ha finalizado)
    int waiting_time;           // Tiempo total acumulado en espera dentro de READY
    int turnaround_time;        // Tiempo total de retorno: Completion Time - Arrival Time
    int response_time;          // Tiempo de respuesta inicial: Start Time - Arrival Time
    
    struct PCB* siguiente;      // Puntero para implementar listas/colas enlazadas
} PCB;

// Nodo para el historial del Diagrama de Gantt
typedef struct SegmentoGantt {
    char nombre[50];            // Nombre del proceso o "[IDLE]"
    int tick_inicio;            // Instante de reloj inicial del segmento
    int tick_fin;               // Instante de reloj final del segmento
    struct SegmentoGantt* siguiente;
} SegmentoGantt;

/* ============================================================================
 * SUBSISTEMA DE GESTIÓN DE MEMORIA (MMU - FASE II)
 * Diseño desacoplado: el PCB permanece intacto y las estructuras de memoria se
 * vinculan lógicamente mediante el PID del proceso.
 * ============================================================================
 */
#define RAM_TOTAL_KB 64                         // Capacidad total fija de RAM (64 KB)
#define PAGE_SIZE_KB 8                          // Tamaño fijo de página/marco (8 KB)
#define TOTAL_MARCOS (RAM_TOTAL_KB / PAGE_SIZE_KB) // 8 marcos físicos (0..7)
#define MAX_MARCOS_PROCESO 3                    // Conjunto residente fijo por proceso

// Políticas de reemplazo de páginas soportadas
typedef enum {
    REPL_FIFO,          // First-In, First-Out (por defecto al iniciar)
    REPL_LRU            // Least Recently Used
} PoliticaReemplazo;

// Representación de un marco físico en la Memoria Principal (RAM)
typedef struct {
    int ocupado;            // 0 = FREE, 1 = Ocupado
    int pid;                // PID propietario (-1 si está FREE)
    int num_pagina;         // Número de página lógica alojada (-1 si FREE)
    int tick_carga;         // Tick (1-based) en que se cargó la página (para FIFO)
    int tick_ultimo_uso;    // Último tick (1-based) en que fue referenciada (para LRU)
} MarcoRAM;

// Entrada individual de la Tabla de Páginas de un proceso
typedef struct {
    int marco_fisico;       // Marco físico asignado en RAM (-1 si no reside en RAM)
    int presente;           // Bit de Presencia (P): 1 = En RAM, 0 = En disco / no cargada
    int tick_carga;         // Tick (1-based) de carga inicial del residente actual
    int tick_ultimo_uso;    // Tick (1-based) del último acceso (Hit o carga)
} PageTableEntry;

// Tabla de Páginas y secuencia de referencias vinculada a un proceso por su PID
typedef struct PageTable {
    int pid;                    // PID del proceso propietario
    int tam_kb;                 // Tamaño lógico solicitado en KB
    int total_paginas;          // ceil(tam_kb / 8.0)
    int burst_time;             // Longitud de la secuencia de referencias (1 a 1 con CPU)
    int marcos_asignados;       // Cantidad actual de marcos ocupados en RAM (0..3)
    PageTableEntry* entradas;   // Arreglo dinámico de tamaño total_paginas
    int* ref_string;            // Secuencia aleatoria de referencias de longitud burst_time
    struct PageTable* siguiente;// Puntero para lista enlazada de tablas por PID
} PageTable;

// Registro cronológico de eventos de acceso a memoria (Hits, Faults y Reemplazos)
typedef struct EventoMemoria {
    int tick;                   // Tick (1-based) en que ocurrió el acceso
    int pid;                    // PID que solicitó la página
    char nombre_proc[50];       // Nombre simbólico del proceso
    int pagina_solicitada;      // Número de página lógica accedida
    int es_hit;                 // 1 = Page Hit, 0 = Page Fault
    int marco_asignado;         // Marco físico usado (-1 si no había marco libre)
    int hubo_reemplazo;         // 1 = Expulsó página víctima, 0 = Asignación en marco libre o Hit
    int pagina_victima;         // Página expulsada si hubo_reemplazo == 1 (-1 en otro caso)
    PoliticaReemplazo politica; // Política activa en el momento del evento
    struct EventoMemoria* siguiente;
} EventoMemoria;

/* ============================================================================
 * DECLARACIÓN DE VARIABLES GLOBALES COMPARTIDAS ENTRE HILOS
 * (Protegidas obligatoriamente mediante sistema_mutex)
 * ============================================================================
 */
extern pthread_mutex_t sistema_mutex; // Cerrojo de sincronización entre CLI y Scheduler

// Colas de procesos
extern PCB* ready_queue;        // Cola de procesos listos para ejecución
extern PCB* running_proc;       // Proceso que actualmente posee la CPU simulada (NULL si IDLE)
extern PCB* terminated_list;    // Lista histórica de procesos culminados
extern PCB* batch_queue;        // Cola de trabajos en lote pendientes por llegar (Arrival Time)

// Historial acumulado para el Diagrama de Gantt
extern SegmentoGantt* gantt_head;
extern SegmentoGantt* gantt_tail;

// Variables de estado y simulación
extern int ultimo_pid;          // Contador autoincremental para los PID
extern int clock_ticks;         // Reloj simulado discreto del sistema (+1 por tick)
extern int cpu_busy_ticks;      // Cantidad de ticks en los que la CPU ejecutó trabajo útil
extern int speed_ms;            // Velocidad del reloj: duración del retardo real (en ms)
extern AlgoritmoSched sched_algorithm; // Algoritmo activo (SCHED_RR o SCHED_SRTF)
extern int rr_quantum;          // Quantum actual configurado para Round Robin (defecto: 2)
extern int sim_running;         // Bandera: 1 = En ejecución (start), 0 = Pausado (pause)
extern int sim_exit;            // Bandera: 1 = Señal de terminación limpia para los hilos

/* ============================================================================
 * PROTOTIPOS DE FUNCIONES DEL SISTEMA
 * ============================================================================
 */
// Funciones del ciclo de vida del Kernel
void kernel_init(void);
void kernel_destroy(void);

// Funciones del Hilo Motor de Scheduling (CPU)
void* cpu_scheduler_thread_func(void* arg);
void registrar_gantt(const char* nombre, int inicio, int fin);

// Funciones de gestión y búsqueda de procesos
PCB* crear_pcb(const char* nombre, int burst, int prioridad, int arrival);
void encolar_ready(PCB* pcb);
void encolar_batch(PCB* pcb);
PCB* buscar_pcb_global(int pid);
int cargar_archivo_batch(const char* ruta_archivo);

// Hilo CLI
void* cli_thread_func(void* arg);

// Funciones del subsistema de memoria (MMU)
void mmu_init(void);
void mmu_destroy(void);
void mmu_registrar_proceso(int pid, int burst_time, int tam_kb);
void mmu_acceder_pagina(int pid, int indice_ref, int clock_tick);
void mmu_liberar_proceso(int pid);

// Funciones de configuración e inspección de la MMU (para integración CLI)
int mmu_set_politica(const char* algoritmo);
PoliticaReemplazo mmu_get_politica(void);
PageTable* mmu_buscar_pagetable(int pid);
void mmu_imprimir_ram(void);
int mmu_imprimir_pagetable(int pid);
void mmu_imprimir_pagefaults(void);

/* ============================================================================
 * SNAPSHOT DE ESTADO PARA LA INTERFAZ GRÁFICA OPCIONAL (BONUS GUI - RAYLIB)
 * Permite que gui_mmu.c consulte el estado de la RAM, procesos y eventos
 * recientes bajo sistema_mutex manteniendo el desacoplamiento modular.
 * ============================================================================
 */
#define GUI_MAX_EVENTOS 12
#define GUI_MAX_PROCESOS 16

typedef struct {
    int pid;
    char nombre[50];
    EstadoProceso estado;
    int tam_kb;
    int total_paginas;
    int marcos_asignados;
    int tiempo_restante;
    int burst_time;
} ProcesoResumenGUI;

typedef struct {
    MarcoRAM marcos[TOTAL_MARCOS];
    char nombres_marcos[TOTAL_MARCOS][50];
    PoliticaReemplazo politica;
    AlgoritmoSched algoritmo_cpu;
    int rr_quantum;
    int clock_ticks;
    int sim_running;
    int running_pid;
    char running_nombre[50];
    int total_referencias;
    int total_hits;
    int total_faults;
    int total_reemplazos;
    int ultimo_marco_accedido;
    int ultimo_tick_evento;
    int num_eventos;
    EventoMemoria eventos_recientes[GUI_MAX_EVENTOS]; // Más reciente en índice 0
    int num_procesos;
    ProcesoResumenGUI procesos[GUI_MAX_PROCESOS];
} MMUSnapshot;

// Snapshot de solo lectura para la GUI y control del módulo gráfico (gui_mmu.c)
void mmu_obtener_snapshot(MMUSnapshot* snap);
int gui_iniciar(void);
void gui_detener(void);
int gui_esta_activa(void);

#endif // KERNEL_H