/* Shared controls, timing, presentation, and deterministic benchmark driver. */
#include <vircon.h>

#include "benchmark.h"
#include "count_repeat.h"
#include "fps_counter.h"
#include "workload.h"

enum { CYCLES_PER_FRAME = 250000, TOUR_FRAMES = 60 };

static const Workload *const workloads[] = {
    &boids_workload, &bunnies_workload, &alpha_workload, &tilemap_workload
};
enum {
    WORKLOAD_COUNT = sizeof(workloads) / sizeof(workloads[0]),
    CASES_PER_WORKLOAD = sizeof(workloads[0]->tour_values) / sizeof(workloads[0]->tour_values[0]),
    TOUR_CASE_COUNT = WORKLOAD_COUNT * CASES_PER_WORKLOAD
};
static int tour_case;

/* Dim the workload behind the HUD using a scaled translucent BIOS pixel. */
static void draw_hud_background(void)
{
    select_texture(-1);
    select_region(256);
    set_blending_mode(blending_alpha);
    set_multiply_color(0xB0000000);
    set_drawing_scale(380.0f, 70.0f);
    draw_region_zoomed_at(5, 5);
    set_drawing_scale(1.0f, 1.0f);
    set_multiply_color(color_white);
}

/* Draw the shared HUD before or after a workload, as its pixel budget permits. */
static void draw_hud(const Workload *workload, int cpu_percent, int gpu_percent, float fps)
{
    draw_hud_background();
    print_at(10, 10, workload->name);
    print_at(205, 10, workload->parameter_label);
    print_uint_at(295, 10, (unsigned)workload->get_parameter());
    print_at(10, 30, "FPS:");
    print_fixed_2_at(55, 30, fps);
    print_at(120, 30, "GPU%:");
    print_fixed_2_at(175, 30, (float)gpu_percent / 100.0f);
    print_at(245, 30, "CPU%:");
    print_fixed_2_at(300, 30, (float)cpu_percent / 100.0f);
    if (tour_case != 0) {
        print_at(10, 50, "Benchmark tour:");
        print_uint_at(170, 50, (unsigned)tour_case);
        print_at(180, 50, "/");
        print_uint_at(190, 50, TOUR_CASE_COUNT);
    } else if (workload->get_detail != 0) {
        print_at(10, 50, workload->detail_label);
        print_uint_at(75, 50, workload->get_detail());
        print_at(145, 50, "L/R  DPAD +/-  START");
    } else {
        print_at(10, 50, "L/R mode  DPAD +/-  START tour");
    }
}

/* Update, draw, and measure one frame using the same HUD for each workload. */
static void benchmark_frame(const Workload *workload, int *cpu_percent, int *gpu_percent, FpsCounter *fps_counter)
{
    int start_frame = get_frame_counter();
    int start_cycles = get_cycle_counter();
    int remaining_pixels;

    float fps = (float)fps_counter->hundredths / 100.0f;
    workload->update();
    clear_screen(color_black);
    if (workload->hud_first)
        draw_hud(workload, *cpu_percent, *gpu_percent, fps);
    workload->draw();
    if (!workload->hud_first)
        draw_hud(workload, *cpu_percent, *gpu_percent, fps);

    /* Percentages are stored in hundredths to retain fractional precision. */
    *cpu_percent = ((get_frame_counter() - start_frame) * CYCLES_PER_FRAME +
                    get_cycle_counter() - start_cycles) / (CYCLES_PER_FRAME / 10000);
    remaining_pixels = get_gpu_remaining_pixels();
    if (remaining_pixels < 0)
        remaining_pixels = 0;
    else if (remaining_pixels > gpu_pixels_per_frame)
        remaining_pixels = gpu_pixels_per_frame;
    int used_pixels = gpu_pixels_per_frame - remaining_pixels;
    int pixels_per_percent = gpu_pixels_per_frame / 100;
    *gpu_percent = (used_pixels / pixels_per_percent) * 100 +
                   (used_pixels % pixels_per_percent) * 100 / pixels_per_percent;
    end_frame();
    fps_counter_complete(fps_counter, (unsigned)get_frame_counter());
}

/* Run fixed workloads and leave a completion marker for headless profiling. */
static void run_tour(void)
{
    int cpu_percent = 0;
    int gpu_percent = 0;
    int completed_cases = 0;
    int checksum = 0;
    FpsCounter fps_counter;
    for (unsigned i = 0; i < TOUR_CASE_COUNT; ++i) {
        const Workload *workload = workloads[i / CASES_PER_WORKLOAD];
        tour_case = (int)i + 1;
        workload->reset();
        workload->set_parameter(workload->tour_values[i % CASES_PER_WORKLOAD]);
        /* Begin each timed case at a display-frame boundary after setup. */
        end_frame();
        cpu_percent = 0;
        gpu_percent = 0;
        unsigned start_frame = (unsigned)get_frame_counter();
        fps_counter_reset(&fps_counter, start_frame);
        unsigned updates = 0;
        unsigned cpu_total = 0;
        unsigned gpu_total = 0;
        do {
            benchmark_frame(workload, &cpu_percent, &gpu_percent, &fps_counter);
            cpu_total += (unsigned)cpu_percent;
            gpu_total += (unsigned)gpu_percent;
            ++updates;
        } while ((unsigned)get_frame_counter() - start_frame < TOUR_FRAMES);
        /* Publish a checkpoint for simulator tools. Drawing point Y above the
         * screen carries the workload ID and count/1000; X carries count%1000. Colour
         * carries percentage hundredths and scale X carries FPS. */
        unsigned elapsed = (unsigned)get_frame_counter() - start_frame;
        unsigned fps_hundredths = updates * 6000u / elapsed;
        unsigned average_cpu = cpu_total / updates;
        unsigned average_gpu = gpu_total / updates;
        if (average_cpu > 262143u) average_cpu = 262143u;
        set_multiply_color((int)(average_gpu | (average_cpu << 14)));
        set_drawing_scale((float)fps_hundredths / 100.0f, 1.0f);
        int count = workload->get_parameter();
        set_drawing_point(count % 1000, 1200 + (int)(i / CASES_PER_WORKLOAD) * 10 + count / 1000);
        set_multiply_color(color_white);
        set_drawing_scale(1.0f, 1.0f);
        checksum += (int)(i + 1) * (count + 1);
        ++completed_cases;
    }
    /* GPU drawing coordinates are clamped, so keep the checksum in range. */
    // Clear the result marker so the completion write triggers the watchpoint.
    set_drawing_point(0, 0);
    set_drawing_point(checksum % 997, 1300 + completed_cases);
    tour_case = 0;
}

/* Run the interactive controller; Start launches the deterministic tour. */
void run_benchmark(void)
{
    int mode = 0;
    const Workload *workload = workloads[mode];
    int cpu_percent = 0;
    int gpu_percent = 0;
    int prev_left = 0, prev_right = 0, prev_start = 0;
    CountRepeat vertical_repeat = {0}, horizontal_repeat = {0};
    FpsCounter fps_counter;

    select_gamepad(0);
    workload->reset();
    fps_counter_reset(&fps_counter, (unsigned)get_frame_counter());
    for (;;) {
        int up = gamepad_up() > 0;
        int down = gamepad_down() > 0;
        int dpad_left = gamepad_left() > 0;
        int dpad_right = gamepad_right() > 0;
        int left = gamepad_button_l() > 0;
        int right = gamepad_button_r() > 0;
        int start = gamepad_button_start() > 0;
        if (start && !prev_start) {
            run_tour();
            /* Resume the selected workload and wait for a new Start press. */
            workload->reset();
            fps_counter_reset(&fps_counter, (unsigned)get_frame_counter());
            cpu_percent = 0;
            gpu_percent = 0;
            vertical_repeat.direction = 0;
            horizontal_repeat.direction = 0;
            prev_left = gamepad_button_l() > 0;
            prev_right = gamepad_button_r() > 0;
            prev_start = 1;
            continue;
        }
        if ((left && !prev_left) || (right && !prev_right)) {
            if (right && !prev_right)
                mode = mode == WORKLOAD_COUNT - 1 ? 0 : mode + 1;
            else
                mode = mode == 0 ? WORKLOAD_COUNT - 1 : mode - 1;
            workload = workloads[mode];
            workload->reset();
            fps_counter_reset(&fps_counter, (unsigned)get_frame_counter());
            cpu_percent = 0;
            gpu_percent = 0;
            vertical_repeat.direction = 0;
            horizontal_repeat.direction = 0;
        }
        {
            unsigned frame = (unsigned)get_frame_counter();
            int vertical = count_repeat_steps(&vertical_repeat, up ? 1 : (down ? -1 : 0), frame);
            int horizontal = count_repeat_steps(&horizontal_repeat, dpad_right ? 1 : (dpad_left ? -1 : 0), frame);
            if (vertical != 0 || horizontal != 0) {
                int count = workload->get_parameter() + vertical * workload->vertical_step + horizontal;
                workload->set_parameter(count);
            }
        }
        prev_left = left;
        prev_right = right;
        prev_start = start;
        benchmark_frame(workload, &cpu_percent, &gpu_percent, &fps_counter);
    }
}
