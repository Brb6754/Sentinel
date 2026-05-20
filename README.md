# Sentinel Container: Motor de Aislamiento y Gestión de Recursos basado en el Kernel de Linux

## 📋 Descripción del Proyecto
[cite_start]**Sentinel Container** es un motor de contenedores nativo desarrollado para entornos Linux (Ubuntu/Debian)[cite: 8, 9]. [cite_start]El sistema implementa un entorno de ejecución aislado y controlado (similar a un "Docker" simplificado) acoplado con una interfaz gráfica para la administración y el monitoreo en tiempo real[cite: 18]. [cite_start]A diferencia de la virtualización tradicional, no emula hardware, sino que interactúa directamente con las primitivas del Kernel de Linux para optimizar la eficiencia y la seguridad[cite: 19, 36].

---

## 👥 Integrantes del Equipo
* [cite_start]Bruno Rueda Betancour [cite: 3]
* [cite_start]Luis Jaime Enriquez Martínez [cite: 4]
* [cite_start]José Pablo García Zamudio [cite: 5]
* [cite_start]Santiago Antonio Punyed González [cite: 6]
* [cite_start]Rafael Salvador Nuñez Solis [cite: 7]

---

## 🔍 Planteamiento del Problema
[cite_start]El desarrollo de este sistema aborda tres fallas críticas en la ejecución simultánea de procesos en un mismo núcleo de sistema operativo[cite: 11, 12]:

1.  [cite_start]**Falta de Aislamiento:** Riesgo latente donde un proceso comprometido puede acceder a la raíz del sistema de archivos (`/`), comprometiendo otros procesos e información del sistema[cite: 14].
2.  [cite_start]**Conflictos en el Sistema de Archivos:** Inestabilidad en el árbol de directorios provocada por la ejecución de aplicaciones con múltiples dependencias o diseñadas para otras distribuciones[cite: 15].
3.  [cite_start]**Agotamiento de Recursos (*Resource Starvation*):** Procesos sin límites predefinidos que consumen la totalidad de los recursos de la máquina, impidiendo la ejecución de otros procesos esenciales[cite: 16].

---

## 🛠️ Arquitectura del Sistema (Módulos Básicos)

### 1. Módulo de Aislamiento
* [cite_start]**Mecanismo:** Utiliza la llamada al sistema `chroot` en combinación con Linux Namespaces (`PID`, `MNT`, `UTS`)[cite: 21].
* [cite_start]**Objetivo:** Lanzar aplicaciones tanto gráficas como de consola dentro de un sistema de archivos independiente (Debian) [cite: 21][cite_start], garantizando que el proceso opere bajo la ilusión de ejecutarse en su propio SO dedicado[cite: 22].

### 2. Módulo de Control de Hardware (Cgroups)
* [cite_start]**Mecanismo:** Interfaz de control que interactúa directamente con el sistema de archivos virtual `/sys/fs/cgroup`[cite: 24].
* [cite_start]**Objetivo:** Configurar y modificar en tiempo real los límites físicos de Memoria RAM y las cuotas de uso de CPU asignadas al contenedor[cite: 23, 24].

### 3. Módulo de Telemetría y Monitoreo
* [cite_start]**Mecanismo:** Tablero de control (Dashboard) que extrae métricas de rendimiento directamente desde el sistema de archivos de emulación del kernel `/proc`[cite: 25].
* [cite_start]**Estructura de Datos:** Actualización asíncrona automatizada mediante hilos (`threads`) de ejecución[cite: 27].

---

## 📊 Telemetría y Visualización en Tiempo Real

[cite_start]El sistema realiza un seguimiento continuo de las siguientes métricas[cite: 26, 27]:

| Métrica | Origen de Datos / Mecanismo | Descripción |
| :--- | :--- | :--- |
| **Uso de CPU** | [cite_start]`/proc/[pid]/stat` [cite: 29] | [cite_start]Medición precisa en *jiffies* / milisegundos[cite: 29]. |
| **Consumo de RAM** | [cite_start]`memory.usage_in_bytes` (Cgroup) [cite: 29] | [cite_start]Consumo de memoria real del contenedor[cite: 29]. |
| **Mapeo de PIDs** | [cite_start]Abstracción de Namespace de Procesos [cite: 30] | [cite_start]Diferenciación explícita entre el PID real (Host) y el PID interno[cite: 30]. |
| **E/S de Disco** | [cite_start]Monitoreo del proceso aislado [cite: 31] | [cite_start]Tasa de lectura y escritura en tiempo real[cite: 31]. |
| **Uptime** | [cite_start]Temporizador del entorno [cite: 32] | [cite_start]Contador preciso del tiempo de ejecución del contenedor[cite: 32]. |

### Componentes de la Interfaz Gráfica (GUI)
* [cite_start]**Gráfica de Áreas (Tiempo Real):** Comparativa visual entre el consumo actual de memoria del contenedor y el límite físico estricto impuesto por el administrador[cite: 33].
* [cite_start]**Gráfica de Barras:** Monitoreo activo de la carga de trabajo en los núcleos de CPU afectados/asignados al contenedor[cite: 34].

---

## ⚙️ Entorno de Desarrollo
* [cite_start]**Sistema Operativo Base:** Linux (Distribuciones sugeridas: Ubuntu / Debian)[cite: 9].
* [cite_start]**Dependencias del Kernel:** Soporte nativo para Namespaces, Cgroups v1/v2, y la llamada `chroot`[cite: 21, 23, 24].
