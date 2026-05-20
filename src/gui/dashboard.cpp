#include "sentinel/gui/dashboard.h"

// ═════════════════════════════════════════════════════════════════════════════
// Rama GTK4 — activa solo cuando CMake encuentra libgtk-4-dev
// ═════════════════════════════════════════════════════════════════════════════
#ifdef SENTINEL_GUI_ENABLED

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>

#include <gtk/gtk.h>     // GTK4 + Cairo (incluido transitivamente)

namespace sentinel::gui {

// ─────────────────────────────────────────────────────────────────────────────
// Dashboard::State — todos los tipos GTK4 viven aquí, ocultos del header
// ─────────────────────────────────────────────────────────────────────────────
struct Dashboard::State {
    // ── Referencias al backend ────────────────────────────────────────────
    CgroupManager&     cgroup;
    TelemetryMonitor&  monitor;
    std::string        container_id;
    std::atomic<bool>& alive;

    // ── Widgets actualizados en cada tick ─────────────────────────────────
    GtkWidget* window      = nullptr;
    GtkWidget* lbl_pid     = nullptr;   // "PID Host: X | PID Contenedor: 1"
    GtkWidget* lbl_uptime  = nullptr;   // "Uptime: HH:MM:SS"
    GtkWidget* lbl_io      = nullptr;   // "I/O Lectura: X KB/s | Escritura: Y KB/s"
    GtkWidget* lbl_mem_val = nullptr;   // "X.X MiB / Y MiB"
    GtkWidget* lbl_cpu_val = nullptr;   // "X.X%"
    GtkWidget* lbl_status  = nullptr;   // retroalimentación de acciones

    // ── GtkDrawingArea para Cairo ─────────────────────────────────────────
    GtkWidget* mem_area = nullptr;
    GtkWidget* cpu_area = nullptr;

    // ── Controles de hot-swap ─────────────────────────────────────────────
    GtkWidget* spin_mem_mb = nullptr;  // GtkSpinButton: límite RAM en MB
    GtkWidget* scale_cpu   = nullptr;  // GtkScale: cuota CPU 0–100%

    guint timer_id = 0;

    // ── Buffers de historial para las gráficas (ring via deque) ──────────
    // kHistLen muestras = 60 × 500ms = 30 segundos de ventana deslizante.
    static constexpr int kHistLen = 60;
    std::deque<float> mem_hist;   // bytes
    std::deque<float> cpu_hist;   // porcentaje

    Metrics last{};

    State(CgroupManager& c, TelemetryMonitor& m,
          const std::string& id, std::atomic<bool>& a)
        : cgroup(c), monitor(m), container_id(id), alive(a) {}
};

// ─────────────────────────────────────────────────────────────────────────────
// CSS — tema oscuro consistente con el estilo de una herramienta de sistema
// ─────────────────────────────────────────────────────────────────────────────
static constexpr const char* kCSS = R"css(
window {
    background-color: #0d0d1a;
}
.header-bar {
    background-color: #111122;
    padding: 10px 16px;
    border-bottom: 1px solid #252540;
}
.header-title {
    color: #7ec8e3;
    font-size: 15px;
    font-weight: bold;
    letter-spacing: 1px;
}
.header-id {
    color: #4a6a8a;
    font-size: 12px;
    font-family: monospace;
}
.stats-bar {
    background-color: #111122;
    padding: 6px 16px;
    border-bottom: 1px solid #1e1e38;
}
.stat-label {
    color: #b0b0cc;
    font-size: 12px;
    font-family: monospace;
}
.chart-panel {
    background-color: #0f0f20;
    margin: 6px;
    border-radius: 8px;
    padding: 8px;
    border: 1px solid #1e1e38;
}
.chart-title {
    color: #7ec8e3;
    font-size: 11px;
    font-weight: bold;
    letter-spacing: 2px;
    padding: 2px 4px;
}
.chart-value {
    color: #e8e8f8;
    font-size: 16px;
    font-weight: bold;
    font-family: monospace;
    padding: 4px 6px;
}
.controls-bar {
    background-color: #111122;
    padding: 10px 16px;
    border-top: 1px solid #252540;
}
.ctrl-label {
    color: #8888aa;
    font-size: 12px;
}
button.apply-btn {
    background-color: #1a3a6a;
    color: #d0e8ff;
    border-radius: 6px;
    padding: 5px 18px;
    font-size: 12px;
    font-weight: bold;
    border: 1px solid #2a5aaa;
}
button.apply-btn:hover {
    background-color: #204a8a;
}
.status-ok {
    color: #4caf50;
    font-size: 11px;
    font-family: monospace;
}
.status-warn {
    color: #ff7043;
    font-size: 11px;
    font-family: monospace;
}
)css";

// ─────────────────────────────────────────────────────────────────────────────
// Helpers Cairo compartidos
// ─────────────────────────────────────────────────────────────────────────────

// Dibuja 3 líneas de cuadrícula horizontales al 25%, 50% y 75% del área.
static void draw_grid(cairo_t* cr,
                      double x0, double y0, double w, double h) {
    cairo_set_source_rgba(cr, 1, 1, 1, 0.05);
    cairo_set_line_width(cr, 1);
    for (int p = 1; p <= 3; ++p) {
        const double gy = y0 + h * (1.0 - p * 0.25);
        cairo_move_to(cr, x0,     gy);
        cairo_line_to(cr, x0 + w, gy);
    }
    cairo_stroke(cr);
}

// ─────────────────────────────────────────────────────────────────────────────
// Gráfica de Áreas — Consumo de Memoria RAM
//
// Diseño visual:
//   • Área rellena con gradiente azul (máximo saturación arriba).
//   • Línea sólida sobre el área para marcar el valor actual.
//   • Línea discontinua roja que indica el límite hard de memory.max.
//   • Los N datos se alinean a la DERECHA: el más reciente está en el borde
//     derecho, igual que el comportamiento de htop/grafana.
// ─────────────────────────────────────────────────────────────────────────────
static void cb_draw_mem(GtkDrawingArea*, cairo_t* cr,
                         int W, int H, gpointer data) {
    auto* s = static_cast<Dashboard::State*>(data);

    // Fondo
    cairo_set_source_rgb(cr, 0.05, 0.05, 0.10);
    cairo_paint(cr);

    const int N = static_cast<int>(s->mem_hist.size());
    if (N < 2) return;

    // Padding interno del área de dibujo
    constexpr double PX = 8.0, PY = 6.0;
    const double w = W - 2 * PX;
    const double h = H - 2 * PY;
    if (w < 1 || h < 1) return;

    // ── Escala del eje Y ────────────────────────────────────────────────────
    // Si hay un límite hard, lo usamos como techo. Si no, 1.25× del máximo
    // histórico para dejar margen visual.
    double y_max = (s->last.mem_limit > 0)
                   ? static_cast<double>(s->last.mem_limit)
                   : 0.0;
    for (float v : s->mem_hist) if (v > y_max) y_max = v;
    if (y_max < 1.0) y_max = 1.0;
    if (s->last.mem_limit <= 0) y_max *= 1.25;

    // Conversión posición → coordenada de pantalla.
    // Los datos se colocan en las últimas N posiciones de un eje de kHistLen.
    const int kLen = Dashboard::State::kHistLen;
    const int off  = kLen - N;   // offset: las primeras posiciones vacías
    const auto px  = [&](int pos) -> double {
        return PX + static_cast<double>(pos) / (kLen - 1) * w;
    };
    const auto py  = [&](double v) -> double {
        return PY + h - (v / y_max) * h;
    };

    // ── Cuadrícula ──────────────────────────────────────────────────────────
    draw_grid(cr, PX, PY, w, h);

    // ── Relleno del área (gradiente azul) ───────────────────────────────────
    cairo_move_to(cr, px(off), PY + h);
    for (int i = 0; i < N; ++i)
        cairo_line_to(cr, px(off + i), py(s->mem_hist[i]));
    cairo_line_to(cr, px(off + N - 1), PY + h);
    cairo_close_path(cr);

    cairo_pattern_t* pat = cairo_pattern_create_linear(0, PY, 0, PY + h);
    cairo_pattern_add_color_stop_rgba(pat, 0.0, 0.18, 0.62, 1.00, 0.80);
    cairo_pattern_add_color_stop_rgba(pat, 1.0, 0.18, 0.62, 1.00, 0.06);
    cairo_set_source(cr, pat);
    cairo_fill(cr);
    cairo_pattern_destroy(pat);

    // ── Línea superior (valor actual) ────────────────────────────────────────
    cairo_move_to(cr, px(off), py(s->mem_hist[0]));
    for (int i = 1; i < N; ++i)
        cairo_line_to(cr, px(off + i), py(s->mem_hist[i]));
    cairo_set_source_rgba(cr, 0.45, 0.78, 1.00, 1.0);
    cairo_set_line_width(cr, 2.0);
    cairo_stroke(cr);

    // ── Línea de límite hard (roja discontinua) ───────────────────────────────
    // Solo se dibuja si hay un límite configurado. Indica visualmente hasta
    // dónde puede crecer el RSS antes de que el kernel active el OOM-killer.
    if (s->last.mem_limit > 0) {
        const double ly       = py(static_cast<double>(s->last.mem_limit));
        const double dashes[] = {8.0, 4.0};
        cairo_set_dash(cr, dashes, 2, 0);
        cairo_set_source_rgba(cr, 1.0, 0.28, 0.28, 0.85);
        cairo_set_line_width(cr, 1.5);
        cairo_move_to(cr, PX,     ly);
        cairo_line_to(cr, PX + w, ly);
        cairo_stroke(cr);
        cairo_set_dash(cr, nullptr, 0, 0);
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Gráfica de Barras — Carga de CPU
//
// Diseño visual:
//   • Barras verticales proporcionales al % de uso.
//   • Color codificado por nivel: verde < 50%, ámbar 50–80%, rojo > 80%.
//   • Borde superior con opacidad 15% marca el 100% de referencia.
//   • Mismo esquema de alineación derecha que la gráfica de memoria.
// ─────────────────────────────────────────────────────────────────────────────
static void cb_draw_cpu(GtkDrawingArea*, cairo_t* cr,
                         int W, int H, gpointer data) {
    auto* s = static_cast<Dashboard::State*>(data);

    cairo_set_source_rgb(cr, 0.05, 0.05, 0.10);
    cairo_paint(cr);

    const int N = static_cast<int>(s->cpu_hist.size());
    if (N < 1) return;

    constexpr double PX = 8.0, PY = 6.0;
    const double w = W - 2 * PX;
    const double h = H - 2 * PY;
    if (w < 1 || h < 1) return;

    draw_grid(cr, PX, PY, w, h);

    const int    kLen  = Dashboard::State::kHistLen;
    const int    off   = kLen - N;
    const double bar_w = w / kLen;

    for (int i = 0; i < N; ++i) {
        const float  v  = std::min(s->cpu_hist[i], 100.0f);
        const double bh = (v / 100.0) * h;
        const double x  = PX + (off + i) * bar_w;
        const double y  = PY + h - bh;

        // Color: verde → ámbar → rojo según nivel de carga
        if (v < 50.0f)
            cairo_set_source_rgb(cr, 0.18, 0.78, 0.44);   // verde
        else if (v < 80.0f)
            cairo_set_source_rgb(cr, 0.95, 0.65, 0.08);   // ámbar
        else
            cairo_set_source_rgb(cr, 0.92, 0.20, 0.20);   // rojo

        cairo_rectangle(cr, x + 1, y, bar_w - 2, bh);
        cairo_fill(cr);
    }

    // Guía al 100% (borde superior)
    cairo_set_source_rgba(cr, 1, 1, 1, 0.15);
    cairo_set_line_width(cr, 1);
    cairo_move_to(cr, PX,     PY);
    cairo_line_to(cr, PX + w, PY);
    cairo_stroke(cr);
}

// ─────────────────────────────────────────────────────────────────────────────
// Timer GTK — polling cada 500 ms
//
// g_timeout_add() garantiza que este callback se ejecute SIEMPRE en el hilo
// del event loop de GTK. Es el único hilo que puede manipular widgets.
// monitor.snapshot() es thread-safe (usa mutex interno).
// ─────────────────────────────────────────────────────────────────────────────
static gboolean cb_tick(gpointer data) {
    auto* s = static_cast<Dashboard::State*>(data);

    // ── Obtener métricas del hilo de telemetría ───────────────────────────
    const Metrics m = s->monitor.snapshot();
    s->last = m;

    // ── Actualizar historial ──────────────────────────────────────────────
    auto push = [](std::deque<float>& dq, float v) {
        dq.push_back(v);
        if (static_cast<int>(dq.size()) > Dashboard::State::kHistLen)
            dq.pop_front();
    };
    push(s->mem_hist, static_cast<float>(m.mem_bytes));
    push(s->cpu_hist, m.cpu_percent);

    // ── Actualizar etiquetas de texto ─────────────────────────────────────
    char buf[256];

    std::snprintf(buf, sizeof(buf),
        "PID Host: %d  |  PID Contenedor: %d",
        m.host_pid, m.container_pid);
    gtk_label_set_text(GTK_LABEL(s->lbl_pid), buf);

    const long hrs = m.uptime_secs / 3600;
    const long min = (m.uptime_secs % 3600) / 60;
    const long sec =  m.uptime_secs % 60;
    std::snprintf(buf, sizeof(buf),
        "Uptime: %02ld:%02ld:%02ld", hrs, min, sec);
    gtk_label_set_text(GTK_LABEL(s->lbl_uptime), buf);

    std::snprintf(buf, sizeof(buf),
        "I/O  Lect: %6.1f KB/s  |  Escr: %6.1f KB/s",
        m.disk_read_kbs, m.disk_write_kbs);
    gtk_label_set_text(GTK_LABEL(s->lbl_io), buf);

    const double mem_mib = m.mem_bytes / (1024.0 * 1024.0);
    if (m.mem_limit > 0)
        std::snprintf(buf, sizeof(buf), "%.1f MiB / %.0f MiB",
                      mem_mib, m.mem_limit / (1024.0 * 1024.0));
    else
        std::snprintf(buf, sizeof(buf), "%.1f MiB / sin limite", mem_mib);
    gtk_label_set_text(GTK_LABEL(s->lbl_mem_val), buf);

    std::snprintf(buf, sizeof(buf), "%.1f%%", m.cpu_percent);
    gtk_label_set_text(GTK_LABEL(s->lbl_cpu_val), buf);

    // ── Forzar redibujo de las áreas Cairo ────────────────────────────────
    // gtk_widget_queue_draw() encola un expose-event; el redibujo real
    // ocurre en el siguiente frame del compositor, no inmediatamente.
    gtk_widget_queue_draw(s->mem_area);
    gtk_widget_queue_draw(s->cpu_area);

    // ── Detectar muerte del contenedor ────────────────────────────────────
    if (!s->alive.load()) {
        gtk_label_set_text(GTK_LABEL(s->lbl_status), "Contenedor detenido");
        gtk_widget_add_css_class(s->lbl_status, "status-warn");
        s->timer_id = 0;
        return G_SOURCE_REMOVE;  // detener el timer
    }

    return G_SOURCE_CONTINUE;   // seguir disparando
}

// ─────────────────────────────────────────────────────────────────────────────
// Callback del botón "Aplicar Cambios"
//
// Llama directamente a set_memory_limit() y set_cpu_limit() del CgroupManager.
// El kernel aplica los nuevos límites de forma inmediata (hot-swap):
//   • memory.max: el OOM-killer entra en acción si el RSS ya supera el nuevo límite.
//   • cpu.max:    el scheduler CFS aplica el throttling en el siguiente período.
// ─────────────────────────────────────────────────────────────────────────────
static void cb_apply_limits(GtkButton*, gpointer data) {
    auto* s = static_cast<Dashboard::State*>(data);

    const double mem_mb  = gtk_spin_button_get_value(GTK_SPIN_BUTTON(s->spin_mem_mb));
    const int    cpu_pct = static_cast<int>(gtk_range_get_value(GTK_RANGE(s->scale_cpu)));

    const size_t mem_bytes = static_cast<size_t>(mem_mb) * 1024ULL * 1024ULL;

    const int r_mem = s->cgroup.set_memory_limit(mem_bytes);
    const int r_cpu = s->cgroup.set_cpu_limit(cpu_pct);

    char buf[80];
    if (r_mem == 0 && r_cpu == 0) {
        std::snprintf(buf, sizeof(buf),
            "Aplicado: RAM=%.0f MB  CPU=%d%%", mem_mb, cpu_pct);
        gtk_widget_remove_css_class(s->lbl_status, "status-warn");
        gtk_widget_add_css_class(s->lbl_status, "status-ok");
    } else {
        std::snprintf(buf, sizeof(buf), "Error al aplicar limites (root?)");
        gtk_widget_remove_css_class(s->lbl_status, "status-ok");
        gtk_widget_add_css_class(s->lbl_status, "status-warn");
    }
    gtk_label_set_text(GTK_LABEL(s->lbl_status), buf);
}

// ─────────────────────────────────────────────────────────────────────────────
// Helpers de construcción de UI
// ─────────────────────────────────────────────────────────────────────────────
static GtkWidget* new_label(const char* text, const char* css_class,
                             float xalign = 0.0f) {
    GtkWidget* w = gtk_label_new(text);
    gtk_widget_add_css_class(w, css_class);
    gtk_label_set_xalign(GTK_LABEL(w), xalign);
    return w;
}

static GtkWidget* new_box(GtkOrientation orient, int spacing,
                           const char* css_class = nullptr) {
    GtkWidget* b = gtk_box_new(orient, spacing);
    if (css_class) gtk_widget_add_css_class(b, css_class);
    return b;
}

// ─────────────────────────────────────────────────────────────────────────────
// build_window — llamado por la señal "activate" de GtkApplication
//
// Layout (top → bottom):
//   [header bar]   título + container-id
//   [stats row]    PID | uptime | I/O
//   [charts row]   [panel RAM: GtkDrawingArea] | [panel CPU: GtkDrawingArea]
//   [controls]     SpinButton RAM | Scale CPU | botón Aplicar
// ─────────────────────────────────────────────────────────────────────────────
static void build_window(GtkApplication* app, gpointer data) {
    auto* s = static_cast<Dashboard::State*>(data);

    // ── Ventana ──────────────────────────────────────────────────────────────
    s->window = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(s->window), "Sentinel Container Monitor");
    gtk_window_set_default_size(GTK_WINDOW(s->window), 940, 620);

    GtkWidget* root = new_box(GTK_ORIENTATION_VERTICAL, 0);
    gtk_window_set_child(GTK_WINDOW(s->window), root);

    // ── CSS global ───────────────────────────────────────────────────────────
    GtkCssProvider* css = gtk_css_provider_new();
    gtk_css_provider_load_from_data(css, kCSS, -1);
    gtk_style_context_add_provider_for_display(
        gdk_display_get_default(),
        GTK_STYLE_PROVIDER(css),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    // ── Header bar ───────────────────────────────────────────────────────────
    {
        GtkWidget* hbar = new_box(GTK_ORIENTATION_HORIZONTAL, 8, "header-bar");
        gtk_widget_set_hexpand(hbar, TRUE);

        GtkWidget* title = new_label("SENTINEL CONTAINER MONITOR", "header-title");
        gtk_widget_set_hexpand(title, TRUE);
        gtk_box_append(GTK_BOX(hbar), title);

        gtk_box_append(GTK_BOX(hbar),
            new_label(s->container_id.c_str(), "header-id", 1.0f));

        gtk_box_append(GTK_BOX(root), hbar);
    }

    // ── Stats row ────────────────────────────────────────────────────────────
    {
        GtkWidget* sbar = new_box(GTK_ORIENTATION_HORIZONTAL, 24, "stats-bar");
        gtk_widget_set_hexpand(sbar, TRUE);

        s->lbl_pid    = new_label("PID Host: --  |  PID Contenedor: 1",
                                   "stat-label");
        s->lbl_uptime = new_label("Uptime: 00:00:00",
                                   "stat-label", 0.5f);
        s->lbl_io     = new_label("I/O  Lect: 0.0 KB/s  |  Escr: 0.0 KB/s",
                                   "stat-label", 1.0f);

        gtk_widget_set_hexpand(s->lbl_pid, TRUE);
        gtk_box_append(GTK_BOX(sbar), s->lbl_pid);
        gtk_box_append(GTK_BOX(sbar), s->lbl_uptime);
        gtk_box_append(GTK_BOX(sbar), s->lbl_io);
        gtk_box_append(GTK_BOX(root), sbar);
    }

    // ── Charts row ───────────────────────────────────────────────────────────
    {
        GtkWidget* charts = new_box(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_widget_set_hexpand(charts, TRUE);
        gtk_widget_set_vexpand(charts, TRUE);

        // Panel de Memoria RAM
        {
            GtkWidget* panel = new_box(GTK_ORIENTATION_VERTICAL, 4, "chart-panel");
            gtk_widget_set_hexpand(panel, TRUE);
            gtk_widget_set_vexpand(panel, TRUE);

            gtk_box_append(GTK_BOX(panel),
                new_label("MEMORIA RAM", "chart-title"));

            s->mem_area = gtk_drawing_area_new();
            gtk_widget_set_hexpand(s->mem_area, TRUE);
            gtk_widget_set_vexpand(s->mem_area, TRUE);
            gtk_drawing_area_set_draw_func(
                GTK_DRAWING_AREA(s->mem_area),
                cb_draw_mem, s, nullptr);
            gtk_box_append(GTK_BOX(panel), s->mem_area);

            s->lbl_mem_val = new_label("-- MiB / --", "chart-value", 1.0f);
            gtk_box_append(GTK_BOX(panel), s->lbl_mem_val);

            gtk_box_append(GTK_BOX(charts), panel);
        }

        // Panel de CPU
        {
            GtkWidget* panel = new_box(GTK_ORIENTATION_VERTICAL, 4, "chart-panel");
            gtk_widget_set_hexpand(panel, TRUE);
            gtk_widget_set_vexpand(panel, TRUE);

            gtk_box_append(GTK_BOX(panel),
                new_label("USO DE CPU", "chart-title"));

            s->cpu_area = gtk_drawing_area_new();
            gtk_widget_set_hexpand(s->cpu_area, TRUE);
            gtk_widget_set_vexpand(s->cpu_area, TRUE);
            gtk_drawing_area_set_draw_func(
                GTK_DRAWING_AREA(s->cpu_area),
                cb_draw_cpu, s, nullptr);
            gtk_box_append(GTK_BOX(panel), s->cpu_area);

            s->lbl_cpu_val = new_label("0.0%", "chart-value", 1.0f);
            gtk_box_append(GTK_BOX(panel), s->lbl_cpu_val);

            gtk_box_append(GTK_BOX(charts), panel);
        }

        gtk_box_append(GTK_BOX(root), charts);
    }

    // ── Controls row ─────────────────────────────────────────────────────────
    {
        GtkWidget* ctrl = new_box(GTK_ORIENTATION_HORIZONTAL, 12, "controls-bar");
        gtk_widget_set_hexpand(ctrl, TRUE);

        // SpinButton: límite de RAM en MB
        gtk_box_append(GTK_BOX(ctrl), new_label("Limite RAM (MB):", "ctrl-label"));
        s->spin_mem_mb = gtk_spin_button_new_with_range(0, 65536, 64);
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(s->spin_mem_mb),
            s->last.mem_limit > 0
                ? s->last.mem_limit / (1024.0 * 1024.0)
                : 0.0);
        gtk_widget_set_tooltip_text(s->spin_mem_mb,
            "0 = sin limite  |  valor en MB");
        gtk_box_append(GTK_BOX(ctrl), s->spin_mem_mb);

        // Scale: cuota de CPU en porcentaje
        gtk_box_append(GTK_BOX(ctrl), new_label("Limite CPU (%):", "ctrl-label"));
        s->scale_cpu = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL,
                                                 0, 100, 1);
        gtk_scale_set_value_pos(GTK_SCALE(s->scale_cpu), GTK_POS_RIGHT);
        gtk_widget_set_size_request(s->scale_cpu, 220, -1);
        gtk_widget_set_hexpand(s->scale_cpu, TRUE);
        gtk_widget_set_tooltip_text(s->scale_cpu,
            "0 = sin limite  |  1-100 = % de 1 nucleo logico");
        gtk_box_append(GTK_BOX(ctrl), s->scale_cpu);

        // Botón Aplicar
        GtkWidget* btn = gtk_button_new_with_label("Aplicar Cambios");
        gtk_widget_add_css_class(btn, "apply-btn");
        g_signal_connect(btn, "clicked", G_CALLBACK(cb_apply_limits), s);
        gtk_box_append(GTK_BOX(ctrl), btn);

        // Label de retroalimentación
        s->lbl_status = new_label("", "status-ok");
        gtk_widget_set_hexpand(s->lbl_status, TRUE);
        gtk_box_append(GTK_BOX(ctrl), s->lbl_status);

        gtk_box_append(GTK_BOX(root), ctrl);
    }

    // ── Timer de polling ─────────────────────────────────────────────────────
    // 500 ms coincide con el intervalo del TelemetryMonitor, así la GUI nunca
    // muestra un dato más antiguo de ~1 segundo.
    s->timer_id = g_timeout_add(500, cb_tick, s);

    gtk_widget_show(s->window);
}

// ─────────────────────────────────────────────────────────────────────────────
// Métodos públicos de Dashboard
// ─────────────────────────────────────────────────────────────────────────────

Dashboard::Dashboard(CgroupManager& cgroup, TelemetryMonitor& monitor,
                     const std::string& container_id, std::atomic<bool>& alive)
    : s_(new State(cgroup, monitor, container_id, alive)) {}

Dashboard::~Dashboard() {
    if (s_->timer_id) {
        g_source_remove(s_->timer_id);
        s_->timer_id = 0;
    }
    delete s_;
}

int Dashboard::run(int argc, char** argv) {
    GtkApplication* app = gtk_application_new(
        "io.sentinel.monitor",
        G_APPLICATION_FLAGS_NONE);   // compatible con GLib < 2.74 (Ubuntu 22.04)

    g_signal_connect(app, "activate", G_CALLBACK(build_window), s_);

    const int status = g_application_run(G_APPLICATION(app), argc, argv);
    g_object_unref(app);
    return status;
}

} // namespace sentinel::gui

// ═════════════════════════════════════════════════════════════════════════════
// Rama stub — compilada cuando GTK4 no está disponible (SENTINEL_GUI=OFF)
// ═════════════════════════════════════════════════════════════════════════════
#else

#include <cstdio>

namespace sentinel::gui {

Dashboard::Dashboard(CgroupManager&, TelemetryMonitor&,
                     const std::string&, std::atomic<bool>&)
    : s_(nullptr) {}

Dashboard::~Dashboard() {}

int Dashboard::run(int, char**) {
    std::fprintf(stderr,
        "[gui] Sentinel compilado sin soporte GTK4.\n"
        "      Para habilitar la interfaz grafica:\n"
        "        sudo apt install libgtk-4-dev\n"
        "        cmake -B build -DSENTINEL_GUI=ON && cmake --build build\n");
    return 1;
}

} // namespace sentinel::gui

#endif // SENTINEL_GUI_ENABLED
