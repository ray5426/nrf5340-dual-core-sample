#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/sys/printk.h>
#include <zephyr/device.h>
#include <zephyr/ipc/ipc_service.h>

#define LED1_NODE DT_NODELABEL(led1)

#if !DT_NODE_HAS_STATUS(LED1_NODE, okay)
#error "Unsupported board: LED1 node is not available"
#endif

static const struct gpio_dt_spec led = GPIO_DT_SPEC_GET(LED1_NODE, gpios);

static K_SEM_DEFINE(ipc_bound_sem, 0, 1);
static volatile uint8_t requested_led_state;
static volatile bool update_pending;

static void ipc_bound(void *priv)
{
	k_sem_give(&ipc_bound_sem);
}

static void ipc_received(const void *data, size_t len, void *priv)
{
	if (len >= 1U) {
		requested_led_state = ((const uint8_t *)data)[0] ? 1U : 0U;
		update_pending = true;
	}
}

static struct ipc_ept_cfg led_sync_ept_cfg = {
	.cb = {
		.bound = ipc_bound,
		.received = ipc_received,
	},
};

int main(void)
{
	const struct device *ipc0 = DEVICE_DT_GET(DT_NODELABEL(ipc1));
	struct ipc_ept led_sync_ept;
	int ret;

	printk("[CPUNET] net_blinky starting\n");

	if (!gpio_is_ready_dt(&led)) {
		printk("[CPUNET] LED2 GPIO not ready\n");
		return 0;
	}

	if (gpio_pin_configure_dt(&led, GPIO_OUTPUT_ACTIVE) < 0) {
		printk("[CPUNET] LED2 configure failed\n");
		return 0;
	}

	if (!device_is_ready(ipc0)) {
		printk("[CPUNET] IPC device not ready\n");
		return 0;
	}

	ret = ipc_service_open_instance(ipc0);
	if (ret < 0 && ret != -EALREADY) {
		printk("[CPUNET] ipc_service_open_instance failed: %d\n", ret);
		return 0;
	}

	ret = ipc_service_register_endpoint(ipc0, &led_sync_ept, &led_sync_ept_cfg);
	if (ret < 0) {
		printk("[CPUNET] ipc_service_register_endpoint failed: %d\n", ret);
		return 0;
	}

	k_sem_take(&ipc_bound_sem, K_FOREVER);
	printk("[CPUNET] LED sync endpoint ready\n");

	while (1) {
		if (update_pending) {
			update_pending = false;
			gpio_pin_set_dt(&led, requested_led_state);
			printk("[CPUNET] LED state set to: %s\n", requested_led_state ? "ON" : "OFF");
		}
		k_msleep(10);
	}

	return 0;
}