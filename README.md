# Sentinel Container: Motor de Aislamiento y Gestión de Recursos basado en el Kernel de Linux

## Descripción del Proyecto
**Sentinel Container** es un motor de contenedores nativo desarrollado para entornos Linux (Ubuntu/Debian). El sistema implementa un entorno de ejecución aislado y controlado (similar a un "Docker" simplificado) acoplado con una interfaz gráfica para la administración y el monitoreo en tiempo real. A diferencia de la virtualización tradicional, no emula hardware, sino que interactúa directamente con las primitivas del Kernel de Linux para optimizar la eficiencia y la seguridad.

---

## Integrantes del Equipo
* Bruno Rueda Betancour 
* Luis Jaime Enriquez Martínez 
* José Pablo García Zamudio 
* Santiago Antonio Punyed González 
* Rafael Salvador Nuñez Solis 

---

## Planteamiento del Problema
El desarrollo de este sistema aborda tres fallas críticas en la ejecución simultánea de procesos en un mismo núcleo de sistema operativo[cite: 11, 12]:

1.  **Falta de Aislamiento:** Riesgo latente donde un proceso comprometido puede acceder a la raíz del sistema de archivos (`/`), comprometiendo otros procesos e información del sistema.
2.  **Conflictos en el Sistema de Archivos:** Inestabilidad en el árbol de directorios provocada por la ejecución de aplicaciones con múltiples dependencias o diseñadas para otras distribuciones.
3.  **Agotamiento de Recursos (*Resource Starvation*):** Procesos sin límites predefinidos que consumen la totalidad de los recursos de la máquina, impidiendo la ejecución de otros procesos esenciales.

---

## Arquitectura del Sistema (Módulos Básicos)

### 1. Módulo de Aislamiento
* **Mecanismo:** Utiliza la llamada al sistema `chroot` en combinación con Linux Namespaces (`PID`, `MNT`, `UTS`).
* **Objetivo:** Lanzar aplicaciones tanto gráficas como de consola dentro de un sistema de archivos independiente (Debian) , garantizando que el proceso opere bajo la ilusión de ejecutarse en su propio SO dedicado.

### 2. Módulo de Control de Hardware (Cgroups)
* **Mecanismo:** Interfaz de control que interactúa directamente con el sistema de archivos virtual `/sys/fs/cgroup`.
* **Objetivo:** Configurar y modificar en tiempo real los límites físicos de Memoria RAM y las cuotas de uso de CPU asignadas al contenedor.

### 3. Módulo de Telemetría y Monitoreo
* **Mecanismo:** Tablero de control (Dashboard) que extrae métricas de rendimiento directamente desde el sistema de archivos de emulación del kernel `/proc`.
* **Estructura de Datos:** Actualización asíncrona automatizada mediante hilos (`threads`) de ejecución.

---

## Telemetría y Visualización en Tiempo Real

El sistema realiza un seguimiento continuo de las siguientes métricas:

| Métrica | Origen de Datos / Mecanismo | Descripción |
| :--- | :--- | :--- |
| **Uso de CPU** | `/proc/[pid]/stat`  | Medición precisa en *jiffies* / milisegundos. |
| **Consumo de RAM** | `memory.usage_in_bytes` (Cgroup)  Consumo de memoria real del contenedor. |
| **Mapeo de PIDs** | Abstracción de Namespace de Procesos  | Diferenciación explícita entre el PID real (Host) y el PID interno. |
| **E/S de Disco** | Monitoreo del proceso aislado  | Tasa de lectura y escritura en tiempo real. |
| **Uptime** | Temporizador del entorno | Contador preciso del tiempo de ejecución del contenedor. |

### Componentes de la Interfaz Gráfica (GUI)
* **Gráfica de Áreas (Tiempo Real):** Comparativa visual entre el consumo actual de memoria del contenedor y el límite físico estricto impuesto por el administrador.
* **Gráfica de Barras:** Monitoreo activo de la carga de trabajo en los núcleos de CPU afectados/asignados al contenedor.

---

## Entorno de Desarrollo
* **Sistema Operativo Base:** Linux (Distribuciones sugeridas: Ubuntu / Debian).
* **Dependencias del Kernel:** Soporte nativo para Namespaces, Cgroups v1/v2, y la llamada `chroot`.
