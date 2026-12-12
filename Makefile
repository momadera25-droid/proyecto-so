CC = gcc
CFLAGS = -Wall -Wextra -std=c11 -O2 -pthread
RAYLIB_INC = -Ilib/raylib/include

ifeq ($(OS),Windows_NT)
    TARGET = simulador_kernel.exe
    LDFLAGS = -Llib/raylib/lib -lraylib -lopengl32 -lgdi32 -lwinmm
    CLEAN_CMD = del /Q $(OBJS) $(TARGET) 2>nul
else
    TARGET = simulador_kernel
    LDFLAGS = -lraylib -lGL -lm -lpthread -ldl -lrt -lX11
    CLEAN_CMD = rm -f $(OBJS) $(TARGET)
endif

OBJS = Principal.o Interfaz_CL.o kernel_core.o cpu_scheduler.o mmu.o gui_mmu.o

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) $(OBJS) -o $(TARGET) $(LDFLAGS)

Principal.o: Principal.c kernel.h
	$(CC) $(CFLAGS) -c Principal.c

Interfaz_CL.o: Interfaz_CL.c kernel.h
	$(CC) $(CFLAGS) -c Interfaz_CL.c

kernel_core.o: kernel_core.c kernel.h
	$(CC) $(CFLAGS) -c kernel_core.c

cpu_scheduler.o: cpu_scheduler.c kernel.h
	$(CC) $(CFLAGS) -c cpu_scheduler.c

mmu.o: mmu.c kernel.h
	$(CC) $(CFLAGS) -c mmu.c

gui_mmu.o: gui_mmu.c kernel.h
	$(CC) $(CFLAGS) $(RAYLIB_INC) -c gui_mmu.c

clean:
	$(CLEAN_CMD)

.PHONY: all clean
