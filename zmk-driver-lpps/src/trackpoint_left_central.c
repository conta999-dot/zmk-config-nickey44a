/*
 * SPDX-License-Identifier: MIT
 *
 * Central: drop left split TrackPoint input when disabled; push runtime N to left;
 * Layer-5 via &tp_left_ctl: left (N−/N+/calib on ./ / =, @ toggle), right N on P/;.
 */

#include <lpps.h>
#include <trackpoint_central.h>

#include <zephyr/bluetooth/conn.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/led.h>
#include <zephyr/input/input.h>
#include <zephyr/kernel.h>
#include <zephyr/settings/settings.h>

#include <drivers/behavior.h>
#include <drivers/input_processor.h>

#include <zmk/behavior.h>
#include <zmk/split/central.h>

#if IS_ENABLED(CONFIG_RGBLED_WIDGET)
#include <zmk_rgbled_widget/widget.h>
#endif

#define TP_CTL_TOGGLE       0
#define TP_CTL_LEFT_N_UP    1
#define TP_CTL_LEFT_N_DOWN  2
#define TP_CTL_RIGHT_N_UP   3
#define TP_CTL_RIGHT_N_DOWN 4
#define TP_CTL_LEFT_CALIB     5
#define TP_CTL_RIGHT_TOGGLE   6

#define TP_N_MIN 1
#define TP_N_MAX 127
#define TP_LEFT_N_DEFAULT  20
#define TP_RIGHT_N_DEFAULT CONFIG_LPPS_ACCUM_REPORT

#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)

static bool left_tp_enabled = true;
static bool right_tp_enabled = true;
static int left_tp_accum_n = TP_LEFT_N_DEFAULT;
static int right_tp_accum_n = TP_RIGHT_N_DEFAULT;

static struct k_work_delayable led_restore_work;
static struct k_work_delayable push_left_n_work;

#if DT_NODE_HAS_STATUS(DT_NODELABEL(tpl_led), okay)
static const char *const tpl_led_name = DEVICE_DT_NAME(DT_NODELABEL(tpl_led));
#endif

#if DT_NODE_HAS_STATUS(DT_NODELABEL(lpps_set_accum), okay)
static const char *const lpps_set_accum_name = DEVICE_DT_NAME(DT_NODELABEL(lpps_set_accum));
#endif

#if DT_NODE_HAS_STATUS(DT_NODELABEL(ps_calib), okay)
static const char *const ps_calib_name = DEVICE_DT_NAME(DT_NODELABEL(ps_calib));
#endif

#if DT_NODE_EXISTS(DT_ALIAS(led_red))
static const struct device *const central_led_dev =
    DEVICE_DT_GET(DT_COMPAT_GET_ANY_STATUS_OKAY(gpio_leds));
static const uint8_t central_rgb_idx[] = {DT_NODE_CHILD_IDX(DT_ALIAS(led_red)),
                                          DT_NODE_CHILD_IDX(DT_ALIAS(led_green)),
                                          DT_NODE_CHILD_IDX(DT_ALIAS(led_blue))};

static void central_set_led_color(uint8_t color) {
    if (!device_is_ready(central_led_dev)) {
        return;
    }
    led_off(central_led_dev, central_rgb_idx[0]);
    led_off(central_led_dev, central_rgb_idx[1]);
    led_off(central_led_dev, central_rgb_idx[2]);
    if (color == 1) {
        led_on(central_led_dev, central_rgb_idx[0]);
    } else if (color == 2) {
        led_on(central_led_dev, central_rgb_idx[2]);
    }
}
#else
static void central_set_led_color(uint8_t color) { ARG_UNUSED(color); }
#endif

static void led_restore_work_handler(struct k_work *work) {
    ARG_UNUSED(work);
    central_set_led_color(0);
#if DT_NODE_HAS_STATUS(DT_NODELABEL(tpl_led), okay)
    struct zmk_behavior_binding binding = {
        .behavior_dev = tpl_led_name,
        .param1 = 0,
    };
    struct zmk_behavior_binding_event event = {
        .position = 0,
        .timestamp = k_uptime_get(),
    };
    (void)zmk_split_central_invoke_behavior(0, &binding, event, true);
#endif
}

static void flash_led_brief(uint8_t color) {
    central_set_led_color(color);
#if DT_NODE_HAS_STATUS(DT_NODELABEL(tpl_led), okay)
    struct zmk_behavior_binding binding = {
        .behavior_dev = tpl_led_name,
        .param1 = color,
    };
    struct zmk_behavior_binding_event event = {
        .position = 0,
        .timestamp = k_uptime_get(),
    };
    (void)zmk_split_central_invoke_behavior(0, &binding, event, true);
#endif
    k_work_reschedule(&led_restore_work, K_MSEC(450));
}

static int push_n_to_left_peripheral(void) {
#if DT_NODE_HAS_STATUS(DT_NODELABEL(lpps_set_accum), okay)
    struct zmk_behavior_binding binding = {
        .behavior_dev = lpps_set_accum_name,
        .param1 = left_tp_accum_n,
    };
    struct zmk_behavior_binding_event event = {
        .position = 0,
        .timestamp = k_uptime_get(),
    };
    return zmk_split_central_invoke_behavior(0, &binding, event, true);
#else
    return 0;
#endif
}

static void push_left_n_work_handler(struct k_work *work) {
    ARG_UNUSED(work);
    (void)push_n_to_left_peripheral();
}

static int save_trackpoint_settings(void) {
#if IS_ENABLED(CONFIG_SETTINGS)
    settings_save_one("trackpoint/left_en", &left_tp_enabled, sizeof(left_tp_enabled));
    settings_save_one("trackpoint/right_en", &right_tp_enabled, sizeof(right_tp_enabled));
    settings_save_one("trackpoint/left_n", &left_tp_accum_n, sizeof(left_tp_accum_n));
    settings_save_one("trackpoint/right_n", &right_tp_accum_n, sizeof(right_tp_accum_n));
#endif
    return 0;
}

static void apply_right_tp_accum_n(void) { lpps_set_accum_report(right_tp_accum_n); }

bool zmk_left_trackpoint_is_enabled(void) { return left_tp_enabled; }

#define DT_DRV_COMPAT zmk_input_processor_left_tp_gate

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

static int left_tp_gate_handle_event(const struct device *dev, struct input_event *event,
                                     uint32_t unused, uint32_t unused2,
                                     struct zmk_input_processor_state *state) {
    ARG_UNUSED(dev);
    ARG_UNUSED(unused);
    ARG_UNUSED(unused2);
    ARG_UNUSED(state);

    if (!left_tp_enabled && event->type == INPUT_EV_REL) {
        return ZMK_INPUT_PROC_STOP;
    }
    return ZMK_INPUT_PROC_CONTINUE;
}

static struct zmk_input_processor_driver_api left_tp_gate_api = {
    .handle_event = left_tp_gate_handle_event,
};

#define LEFT_TP_GATE_INST(n)                                                                       \
    DEVICE_DT_INST_DEFINE(n, NULL, NULL, NULL, NULL, POST_KERNEL,                                   \
                          CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, &left_tp_gate_api);

DT_INST_FOREACH_STATUS_OKAY(LEFT_TP_GATE_INST)

#endif

#undef DT_DRV_COMPAT
#define DT_DRV_COMPAT zmk_input_processor_right_tp_gate

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

static int right_tp_gate_handle_event(const struct device *dev, struct input_event *event,
                                      uint32_t unused, uint32_t unused2,
                                      struct zmk_input_processor_state *state) {
    ARG_UNUSED(dev);
    ARG_UNUSED(unused);
    ARG_UNUSED(unused2);
    ARG_UNUSED(state);

    if (!right_tp_enabled && event->type == INPUT_EV_REL) {
        return ZMK_INPUT_PROC_STOP;
    }
    return ZMK_INPUT_PROC_CONTINUE;
}

static struct zmk_input_processor_driver_api right_tp_gate_api = {
    .handle_event = right_tp_gate_handle_event,
};

#define RIGHT_TP_GATE_INST(n)                                                                      \
    DEVICE_DT_INST_DEFINE(n, NULL, NULL, NULL, NULL, POST_KERNEL,                                   \
                          CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, &right_tp_gate_api);

DT_INST_FOREACH_STATUS_OKAY(RIGHT_TP_GATE_INST)

#endif

int trackpoint_ctl_on_pressed(struct zmk_behavior_binding *binding,
                              struct zmk_behavior_binding_event event) {
    ARG_UNUSED(event);

    switch (binding->param1) {
    case TP_CTL_TOGGLE:
        left_tp_enabled = !left_tp_enabled;
        save_trackpoint_settings();
        flash_led_brief(left_tp_enabled ? 2 : 1);
        return ZMK_BEHAVIOR_OPAQUE;
    case TP_CTL_LEFT_N_UP:
        if (left_tp_accum_n < TP_N_MAX) {
            left_tp_accum_n++;
        }
        save_trackpoint_settings();
        push_n_to_left_peripheral();
        flash_led_brief(1);
        return ZMK_BEHAVIOR_OPAQUE;
    case TP_CTL_LEFT_N_DOWN:
        if (left_tp_accum_n > TP_N_MIN) {
            left_tp_accum_n--;
        }
        save_trackpoint_settings();
        push_n_to_left_peripheral();
        flash_led_brief(2);
        return ZMK_BEHAVIOR_OPAQUE;
    case TP_CTL_RIGHT_N_UP:
        if (right_tp_accum_n < TP_N_MAX) {
            right_tp_accum_n++;
        }
        save_trackpoint_settings();
        apply_right_tp_accum_n();
        flash_led_brief(1);
        return ZMK_BEHAVIOR_OPAQUE;
    case TP_CTL_RIGHT_N_DOWN:
        if (right_tp_accum_n > TP_N_MIN) {
            right_tp_accum_n--;
        }
        save_trackpoint_settings();
        apply_right_tp_accum_n();
        flash_led_brief(2);
        return ZMK_BEHAVIOR_OPAQUE;
    case TP_CTL_LEFT_CALIB:
#if DT_NODE_HAS_STATUS(DT_NODELABEL(ps_calib), okay)
        {
            struct zmk_behavior_binding calib_binding = {
                .behavior_dev = ps_calib_name,
            };
            (void)zmk_split_central_invoke_behavior(0, &calib_binding, event, true);
            flash_led_brief(2);
        }
#endif
        return ZMK_BEHAVIOR_OPAQUE;
    case TP_CTL_RIGHT_TOGGLE:
        right_tp_enabled = !right_tp_enabled;
        save_trackpoint_settings();
        flash_led_brief(right_tp_enabled ? 2 : 1);
        return ZMK_BEHAVIOR_OPAQUE;
    default:
        return ZMK_BEHAVIOR_OPAQUE;
    }
}

#if IS_ENABLED(CONFIG_SETTINGS)

static int trackpoint_left_settings_set(const char *name, size_t len, settings_read_cb read_cb,
                                        void *cb_arg) {
    if (settings_name_steq(name, "left_en", NULL)) {
        if (len == sizeof(left_tp_enabled)) {
            read_cb(cb_arg, &left_tp_enabled, len);
        }
    } else if (settings_name_steq(name, "right_en", NULL)) {
        if (len == sizeof(right_tp_enabled)) {
            read_cb(cb_arg, &right_tp_enabled, len);
        }
    } else if (settings_name_steq(name, "left_n", NULL)) {
        if (len == sizeof(left_tp_accum_n)) {
            read_cb(cb_arg, &left_tp_accum_n, len);
            left_tp_accum_n = CLAMP(left_tp_accum_n, TP_N_MIN, TP_N_MAX);
        }
    } else if (settings_name_steq(name, "right_n", NULL)) {
        if (len == sizeof(right_tp_accum_n)) {
            read_cb(cb_arg, &right_tp_accum_n, len);
            right_tp_accum_n = CLAMP(right_tp_accum_n, TP_N_MIN, TP_N_MAX);
            apply_right_tp_accum_n();
        }
    }
    return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(trackpoint_left, "trackpoint", NULL, trackpoint_left_settings_set,
                               NULL, NULL);

#endif

static void on_bt_connected(struct bt_conn *conn, uint8_t err) {
    struct bt_conn_info info;
    if (err || bt_conn_get_info(conn, &info) != 0) {
        return;
    }
    if (info.role == BT_CONN_ROLE_CENTRAL) {
        /* Push persisted left_n once GATT characteristic discovery completes. */
        k_work_reschedule(&push_left_n_work, K_MSEC(1200));
    }
}

static void on_bt_security_changed(struct bt_conn *conn, bt_security_t level,
                                   enum bt_security_err err) {
    struct bt_conn_info info;
    if (err || level < BT_SECURITY_L2 || bt_conn_get_info(conn, &info) != 0) {
        return;
    }
    if (info.role == BT_CONN_ROLE_CENTRAL) {
        k_work_reschedule(&push_left_n_work, K_MSEC(1200));
    }
}

BT_CONN_CB_DEFINE(trackpoint_left_bt_cb) = {
    .connected = on_bt_connected,
    .security_changed = on_bt_security_changed,
};

static int trackpoint_left_central_init(void) {
    k_work_init_delayable(&led_restore_work, led_restore_work_handler);
    k_work_init_delayable(&push_left_n_work, push_left_n_work_handler);
    apply_right_tp_accum_n();
    return 0;
}

SYS_INIT(trackpoint_left_central_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);

#endif
