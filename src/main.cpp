#include <M5Unified.h>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

constexpr uint32_t   microphone_sample_rate_hz        = 44100u;
constexpr size_t     microphone_frame_samples         = 512u;
constexpr size_t     level_history_seconds            = 5u;
constexpr size_t     level_history_updates_per_second = 10u;
constexpr size_t     level_history_entries            = level_history_seconds * level_history_updates_per_second;
constexpr size_t     maximum_level_window_seconds     = 60u;
constexpr size_t     maximum_level_window_entries     = maximum_level_window_seconds * level_history_updates_per_second;
constexpr size_t     current_level_entries            = 5u * level_history_updates_per_second;
constexpr size_t     frame_energy_window_entries      = 11u;
constexpr size_t     spectrum_band_count              = 18u;
constexpr uint32_t   screen_refresh_interval_us       = 1000000u / 60u;
constexpr uint32_t   spectrum_calculation_interval_ms = 1000u / 10u;
constexpr float      microphone_full_scale            = 32768.0f;
constexpr float      microphone_calibration_offset_db = 94.0f;
constexpr float      minimum_display_db               = 20.0f;
constexpr float      maximum_display_db               = 120.0f;
constexpr uint16_t   display_background_color         = 0x0841;
constexpr uint16_t   display_grid_color               = 0x2945;
constexpr uint16_t   display_text_color               = 0xEF7D;
constexpr uint16_t   display_accent_color             = 0x07FF;
constexpr uint16_t   display_spectrum_color           = 0x07E0;
constexpr uint8_t    display_color_depth_bits         = 16u;
constexpr uint32_t   spectrum_task_stack_bytes        = 4096u;
constexpr BaseType_t spectrum_task_core               = 0;
constexpr int16_t    level_center_y                   = 112;
constexpr int16_t    level_unit_center_y              = level_center_y + 2;

enum display_mode_t
{
    display_mode_average = 0,
    display_mode_current [[maybe_unused]],
    display_mode_maximum
};

struct level_history_t
{
    float  energy[level_history_entries];
    size_t count;
    size_t next_index;
};

struct frame_energy_window_t
{
    float  energy[frame_energy_window_entries];
    size_t count;
    size_t next_index;
};

int16_t               microphone_samples[microphone_frame_samples];
float                 spectrum_levels[spectrum_band_count];
float                 spectrum_start_levels[spectrum_band_count];
float                 spectrum_target_levels[spectrum_band_count];
float                 spectrum_displayed_levels[spectrum_band_count];
int16_t               spectrum_samples[microphone_frame_samples];
level_history_t       level_history                  = {};
frame_energy_window_t frame_energy_window            = {};
display_mode_t        display_mode                   = display_mode_average;
float                 current_level_db               = minimum_display_db;
float                 pending_energy_sum             = 0.0f;
size_t                pending_energy_samples         = 0u;
uint32_t              last_screen_refresh_us         = 0u;
uint32_t              last_spectrum_job_ms           = 0u;
uint32_t              spectrum_generation            = 0u;
uint32_t              displayed_generation           = 0u;
uint32_t              spectrum_transition_started_ms = 0u;
M5Canvas              display_canvas(&M5.Display);
TaskHandle_t          spectrum_task_handle = nullptr;
portMUX_TYPE          spectrum_lock        = portMUX_INITIALIZER_UNLOCKED;
bool                  display_canvas_ready = false;
bool                  spectrum_task_ready  = false;
bool                  spectrum_worker_busy = false;

float clamp_level_db(const float level_db)
{
    if (level_db < minimum_display_db)
    {
        return minimum_display_db;
    }

    if (level_db > maximum_display_db)
    {
        return maximum_display_db;
    }

    return level_db;
}

float energy_to_decibels(const float mean_square)
{
    constexpr float minimum_energy = 1.0f;
    const float     rms            = sqrtf(fmaxf(mean_square, minimum_energy));
    const float     decibels       = 20.0f * log10f(rms / microphone_full_scale) + microphone_calibration_offset_db;
    return clamp_level_db(decibels);
}

void level_history_add(const float mean_square)
{
    level_history.energy[level_history.next_index] = mean_square;
    level_history.next_index                       = (level_history.next_index + 1u) % level_history_entries;
    if (level_history.count < level_history_entries)
    {
        ++level_history.count;
    }
}

float level_history_average(const size_t requested_entries)
{
    if (level_history.count == 0u)
    {
        return minimum_display_db;
    }

    const size_t sample_count = (requested_entries < level_history.count) ? requested_entries : level_history.count;
    float        sum          = 0.0f;

    for (size_t index = 0u; index < sample_count; ++index)
    {
        const size_t offset = (level_history.next_index + level_history_entries - 1u - index) % level_history_entries;
        sum                 += level_history.energy[offset];
    }

    return energy_to_decibels(sum / static_cast<float>(sample_count));
}

float level_history_maximum(const size_t requested_entries)
{
    if (level_history.count == 0u)
    {
        return minimum_display_db;
    }

    const size_t sample_count = (requested_entries < level_history.count) ? requested_entries : level_history.count;
    float        maximum_energy = 0.0f;

    for (size_t index = 0u; index < sample_count; ++index)
    {
        const size_t offset = (level_history.next_index + level_history_entries - 1u - index) % level_history_entries;
        if (level_history.energy[offset] > maximum_energy)
        {
            maximum_energy = level_history.energy[offset];
        }
    }

    return energy_to_decibels(maximum_energy);
}

float frame_mean_square(const int16_t* samples, const size_t sample_count)
{
    int64_t sum = 0;
    for (size_t index = 0u; index < sample_count; ++index)
    {
        sum += samples[index];
    }

    const float mean        = static_cast<float>(sum) / static_cast<float>(sample_count);
    float       squared_sum = 0.0f;
    for (size_t index = 0u; index < sample_count; ++index)
    {
        const float centered_sample = static_cast<float>(samples[index]) - mean;
        squared_sum                 += centered_sample * centered_sample;
    }

    return squared_sum / static_cast<float>(sample_count);
}

float frame_energy_window_add(const float frame_energy)
{
    float sorted_energy[frame_energy_window_entries];
    frame_energy_window.energy[frame_energy_window.next_index] = frame_energy;
    frame_energy_window.next_index = (frame_energy_window.next_index + 1u) % frame_energy_window_entries;
    if (frame_energy_window.count < frame_energy_window_entries)
    {
        ++frame_energy_window.count;
    }

    for (size_t index = 0u; index < frame_energy_window.count; ++index)
    {
        sorted_energy[index] = frame_energy_window.energy[index];
    }

    for (size_t index = 1u; index < frame_energy_window.count; ++index)
    {
        const float value    = sorted_energy[index];
        size_t      position = index;
        while ((position > 0u) && (sorted_energy[position - 1u] > value))
        {
            sorted_energy[position] = sorted_energy[position - 1u];
            --position;
        }
        sorted_energy[position] = value;
    }

    if (frame_energy_window.count < 3u)
    {
        return frame_energy;
    }

    float sum = 0.0f;
    for (size_t index = 1u; index < frame_energy_window.count - 1u; ++index)
    {
        sum += sorted_energy[index];
    }

    return sum / static_cast<float>(frame_energy_window.count - 2u);
}

float goertzel_power(const int16_t* samples, const size_t sample_count, const float frequency_hz)
{
    const float angular_frequency = 2.0f * PI * frequency_hz / static_cast<float>(microphone_sample_rate_hz);
    const float coefficient       = 2.0f * cosf(angular_frequency);
    float       previous          = 0.0f;
    float       previous_previous = 0.0f;

    for (size_t index = 0u; index < sample_count; ++index)
    {
        const float current = static_cast<float>(samples[index]) + coefficient * previous - previous_previous;
        previous_previous   = previous;
        previous            = current;
    }

    return previous_previous * previous_previous + previous * previous - coefficient * previous * previous_previous;
}

void calculate_spectrum_levels(const int16_t* samples, const size_t sample_count, float* const levels)
{
    constexpr float lowest_frequency_hz  = 20.0f;
    constexpr float highest_frequency_hz = 20000.0f;
    constexpr float frequency_ratio      = highest_frequency_hz / lowest_frequency_hz;

    for (size_t index = 0u; index < spectrum_band_count; ++index)
    {
        const float position     = static_cast<float>(index) / static_cast<float>(spectrum_band_count - 1u);
        const float frequency_hz = lowest_frequency_hz * powf(frequency_ratio, position);
        const float power        = goertzel_power(samples, sample_count, frequency_hz);
        const float normalized   = log10f(power + 1.0f) / 10.5f;
        levels[index]            = fminf(1.0f, fmaxf(0.0f, normalized));
    }
}

// ReSharper disable once CppParameterMayBeConstPtrOrRef
[[noreturn]] void spectrum_worker_task(void* const parameters)
{
    float calculated_levels[spectrum_band_count];
    (void) parameters;

    /* This task is intentionally a permanent, blocking worker on the other ESP32 core. */
    while (true)
    {
        (void) ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        calculate_spectrum_levels(spectrum_samples, microphone_frame_samples, calculated_levels);

        taskENTER_CRITICAL(&spectrum_lock);
        memcpy(spectrum_levels, calculated_levels, sizeof(spectrum_levels));
        ++spectrum_generation;
        spectrum_worker_busy = false;
        taskEXIT_CRITICAL(&spectrum_lock);
    }
}

void submit_spectrum_job(const int16_t* const samples)
{
    bool should_submit = false;

    if (!spectrum_task_ready)
    {
        calculate_spectrum_levels(samples, microphone_frame_samples, spectrum_levels);
        ++spectrum_generation;
        return;
    }

    taskENTER_CRITICAL(&spectrum_lock);
    if (!spectrum_worker_busy)
    {
        spectrum_worker_busy = true;
        should_submit        = true;
    }
    taskEXIT_CRITICAL(&spectrum_lock);

    if (should_submit)
    {
        memcpy(spectrum_samples, samples, sizeof(spectrum_samples));
        xTaskNotifyGive(spectrum_task_handle);
    }
}

uint32_t copy_spectrum_levels(float* const levels)
{
    uint32_t generation = 0u;
    taskENTER_CRITICAL(&spectrum_lock);
    memcpy(levels, spectrum_levels, sizeof(spectrum_levels));
    generation = spectrum_generation;
    taskEXIT_CRITICAL(&spectrum_lock);
    return generation;
}

void update_displayed_spectrum(const uint32_t now_ms)
{
    float    latest_levels[spectrum_band_count];
    uint32_t latest_generation = copy_spectrum_levels(latest_levels);
    uint32_t elapsed_ms        = now_ms - spectrum_transition_started_ms;
    float    transition        = static_cast<float>(elapsed_ms) / static_cast<float>(spectrum_calculation_interval_ms);

    if (transition > 1.0f)
    {
        transition = 1.0f;
    }

    for (size_t index = 0u; index < spectrum_band_count; ++index)
    {
        spectrum_displayed_levels[index] = spectrum_start_levels[index] + (
                                               spectrum_target_levels[index] - spectrum_start_levels[index]) *
                                           transition;
    }

    if (latest_generation != displayed_generation)
    {
        memcpy(spectrum_start_levels, spectrum_displayed_levels, sizeof(spectrum_start_levels));
        memcpy(spectrum_target_levels, latest_levels, sizeof(spectrum_target_levels));
        displayed_generation           = latest_generation;
        spectrum_transition_started_ms = now_ms;
    }

    elapsed_ms = now_ms - spectrum_transition_started_ms;
    transition = static_cast<float>(elapsed_ms) / static_cast<float>(spectrum_calculation_interval_ms);
    if (transition > 1.0f)
    {
        transition = 1.0f;
    }

    for (size_t index = 0u; index < spectrum_band_count; ++index)
    {
        spectrum_displayed_levels[index] = spectrum_start_levels[index] + (
                                               spectrum_target_levels[index] - spectrum_start_levels[index]) *
                                           transition;
    }
}

void draw_spectrum(lgfx::LovyanGFX &  canvas, const int16_t screen_width, const int16_t screen_height,
                   const float* const levels)
{
    constexpr int16_t chart_height   = 62;
    constexpr int16_t chart_margin_x = 14;
    const int16_t     chart_top      = screen_height - chart_height - 8;
    const int16_t     chart_bottom   = screen_height - 20;
    const int16_t     chart_width    = screen_width - 2 * chart_margin_x;

    for (int16_t line = 1; line <= 2; ++line)
    {
        const int16_t y = chart_top + (chart_bottom - chart_top) * line / 3;
        canvas.drawFastHLine(chart_margin_x, y, chart_width, display_grid_color);
    }

    canvas.drawFastHLine(chart_margin_x, chart_bottom, chart_width, display_text_color);
    for (int16_t x = chart_margin_x; x < chart_margin_x + chart_width; ++x)
    {
        const float   chart_position = static_cast<float>(x - chart_margin_x) / static_cast<float>(chart_width - 1);
        const float   scaled_index = chart_position * static_cast<float>(spectrum_band_count - 1u);
        const size_t  left_index = static_cast<size_t>(scaled_index);
        const size_t  right_index = (left_index + 1u < spectrum_band_count) ? left_index + 1u : left_index;
        const float   fraction = scaled_index - static_cast<float>(left_index);
        const float   level = levels[left_index] + (levels[right_index] - levels[left_index]) * fraction;
        const int16_t y = chart_bottom - static_cast<int16_t>(level * static_cast<float>(chart_bottom - chart_top));
        canvas.drawFastVLine(x, y, chart_bottom - y, display_spectrum_color);
    }
}

void draw_display_frame(lgfx::LovyanGFX &canvas, const float* const levels)
{
    const int16_t screen_width       = (int16_t) M5.Display.width();
    const int16_t screen_height      = (int16_t) M5.Display.height();
    float         displayed_level_db = current_level_db;
    const char*   mode_label         = "";

    if (display_mode == display_mode_average)
    {
        displayed_level_db = level_history_average(level_history_entries);
        mode_label         = "AVG";
    }
    else if (display_mode == display_mode_maximum)
    {
        displayed_level_db = level_history_maximum(maximum_level_window_entries);
        mode_label         = "MAX";
    }

    canvas.fillScreen(display_background_color);
    canvas.setTextColor(display_text_color, display_background_color);
    canvas.setTextSize(1);
    canvas.setTextDatum(top_right);
    canvas.drawString(mode_label, screen_width - 12, 10);
    canvas.setTextDatum(top_left);
    canvas.setTextColor(display_grid_color, display_background_color);
    canvas.drawString("dB SPL", 12, 10);

    char level_text[12];
    (void) snprintf(level_text, sizeof(level_text), "%.1f", static_cast<double>(displayed_level_db));
    canvas.setFont(&fonts::FreeSansBold24pt7b);
    const int16_t level_width = static_cast<int16_t>(canvas.textWidth(level_text));
    canvas.setFont(&fonts::FreeSansBold18pt7b);
    const int16_t unit_width = static_cast<int16_t>(canvas.textWidth("dB"));
    const int16_t unit_gap   = 4;
    const int16_t group_left = (screen_width - level_width - unit_gap - unit_width) / 2;

    canvas.setFont(&fonts::FreeSansBold24pt7b);
    canvas.setTextColor(display_accent_color, display_background_color);
    canvas.setTextDatum(middle_left);
    canvas.drawString(level_text, group_left, level_center_y);
    canvas.setFont(&fonts::FreeSansBold18pt7b);
    canvas.setTextColor(display_text_color, display_background_color);
    canvas.drawString("dB", group_left + level_width + unit_gap, level_unit_center_y);
    draw_spectrum(canvas, screen_width, screen_height, levels);
}

void draw_display(const uint32_t now_ms)
{
    update_displayed_spectrum(now_ms);

    if (display_canvas_ready)
    {
        draw_display_frame(display_canvas, spectrum_displayed_levels);
        display_canvas.pushSprite(0, 0);
        return;
    }

    draw_display_frame(M5.Display, spectrum_displayed_levels);
}

void process_microphone_frame()
{
    const float raw_frame_energy = frame_mean_square(microphone_samples, microphone_frame_samples);
    const float frame_energy     = frame_energy_window_add(raw_frame_energy);
    const float frame_level_db   = energy_to_decibels(frame_energy);
    current_level_db             = frame_level_db;

    pending_energy_sum     += frame_energy * static_cast<float>(microphone_frame_samples);
    pending_energy_samples += microphone_frame_samples;
    if (pending_energy_samples >= microphone_sample_rate_hz / 10u)
    {
        level_history_add(pending_energy_sum / static_cast<float>(pending_energy_samples));
        current_level_db = level_history_average(current_level_entries);
        pending_energy_sum     = 0.0f;
        pending_energy_samples = 0u;
    }

    const uint32_t now_ms = millis();
    if (now_ms - last_spectrum_job_ms >= spectrum_calculation_interval_ms)
    {
        last_spectrum_job_ms = now_ms;
        submit_spectrum_job(microphone_samples);
    }
}

void setup()
{
    auto configuration         = m5::M5Unified::config();
    configuration.internal_mic = true;
    configuration.internal_spk = false;
    M5.begin(configuration);
    M5.Display.setRotation(1);
    M5.Display.setTextWrap(false);
    M5.Display.fillScreen(display_background_color);
    display_canvas.setColorDepth(display_color_depth_bits);
    display_canvas_ready = display_canvas.createSprite(M5.Display.width(), M5.Display.height()) != nullptr;
    M5.Mic.setSampleRate(microphone_sample_rate_hz);
    (void) M5.Mic.begin();
    last_spectrum_job_ms = millis() - spectrum_calculation_interval_ms;

    const BaseType_t task_result = xTaskCreatePinnedToCore(spectrum_worker_task, "spectrum", spectrum_task_stack_bytes,
                                                           nullptr, 1u, &spectrum_task_handle, spectrum_task_core);
    spectrum_task_ready = task_result == pdPASS;
}

void loop()
{
    M5.update();

    if (M5.BtnPWR.wasClicked())
    {
        display_mode = static_cast<display_mode_t>((display_mode + 1) % 3);
    }

    if (M5.Mic.record(microphone_samples, microphone_frame_samples, microphone_sample_rate_hz))
    {
        process_microphone_frame();
    }

    const uint32_t now_us = micros();
    if (now_us - last_screen_refresh_us >= screen_refresh_interval_us)
    {
        last_screen_refresh_us = now_us;
        draw_display(now_us / 1000u);
    }
}
