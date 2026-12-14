#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include "kernel.h"

/*
 * PROYECTO SISTEMAS OPERATIVOS - FASE II (UCAB)
 * SIMULADOR DE KERNEL, PLANIFICADOR DE CPU Y GESTION DE MEMORIA (MMU)
 * ============================================================================
 * ARCHIVO: Principal.c
 * RESPONSABILIDAD:
 *   - Punto de entrada (main) de la aplicacion.
 *   - Inicializa las estructuras globales del kernel, colas, el cerrojo de
 *     sincronizacion (mutex) y el subsistema de memoria (MMU).
 *   - Genera de forma concurrente los hilos principales POSIX:
 *       1. Hilo CLI: Interfaz interactiva de comandos (CPU y memoria/GUI).
 *       2. Hilo Motor de Scheduling: Reloj de CPU, algoritmos (RR / SRTF)
 *          y acceso sincronizado a memoria (paginacion bajo demanda).
 *     (Adicionalmente, el hilo de la GUI con Raylib se lanza bajo demanda
 *      mediante el comando 'gui' y se detiene ordenadamente al salir).
 *   - Sincroniza la finalizacion ordenada de los hilos y libera toda la
 *     memoria dinamica y recursos del kernel y la MMU.
 */

int main(void) {
    // 1. Inicializar estructuras del kernel, colas y el mutex global
    kernel_init();

    pthread_t cli_thread;
    pthread_t cpu_thread;

    // 2. Crear el Hilo Motor de Scheduling (CPU)
    // Este hilo corre en segundo plano gestionando los ticks del reloj y ejecutando procesos
    if (pthread_create(&cpu_thread, NULL, cpu_scheduler_thread_func, NULL) != 0) {
        perror("[ERROR CRITICO]: No se pudo crear el Hilo Motor de Scheduling");
        kernel_destroy();
        return 1;
    }

    // 3. Crear el Hilo CLI (Interfaz de Consola)
    // Este hilo atiende los comandos del usuario de forma reactiva sin bloquear la CPU
    if (pthread_create(&cli_thread, NULL, cli_thread_func, NULL) != 0) {
        perror("[ERROR CRITICO]: No se pudo crear el Hilo CLI");
        sim_exit = 1;
        pthread_join(cpu_thread, NULL);
        kernel_destroy();
        return 1;
    }

    // 4. El hilo principal espera a que el usuario termine su sesión en la CLI (comando 'exit')
    pthread_join(cli_thread, NULL);

    // 5. Garantizar que el motor de CPU y la ventana GUI (si está abierta) se detengan
    sim_exit = 1;
    gui_detener();
    pthread_join(cpu_thread, NULL);

    // 6. Liberación de memoria dinámica y destrucción limpia del mutex
    kernel_destroy();

    printf("\n[SISTEMA]: Simulador finalizado exitosamente. Memoria y recursos liberados.\n");
    return 0;
}
