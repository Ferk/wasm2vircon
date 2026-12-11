/* Interface shared by the benchmark controller and each workload. */
#ifndef BENCHMARK_WORKLOAD_H
#define BENCHMARK_WORKLOAD_H

typedef struct Workload {
    const char *name;
    const char *parameter_label;
    int vertical_step;
    int hud_first;
    int tour_values[2];
    void (*reset)(void);
    int (*get_parameter)(void);
    void (*set_parameter)(int value);
    void (*update)(void);
    void (*draw)(void);
    const char *detail_label;
    unsigned (*get_detail)(void);
} Workload;

extern const Workload boids_workload, bunnies_workload, alpha_workload, tilemap_workload;

#endif
