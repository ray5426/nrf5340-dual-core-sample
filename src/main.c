#include <stdio.h>
#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/device.h>
#include <zephyr/ipc/ipc_service.h>

#define SLEEP_TIME_MS   1000

#define LED0_NODE DT_ALIAS(led0)
static const struct gpio_dt_spec led = GPIO_DT_SPEC_GET(LED0_NODE, gpios);

static K_SEM_DEFINE(ipc_bound_sem, 0, 1);
static struct ipc_ept led_sync_ept;
static bool ipc_ready;

static void ipc_bound(void *priv)
{
	ipc_ready = true;
	k_sem_give(&ipc_bound_sem);
}

static struct ipc_ept_cfg led_sync_ept_cfg = {
	.cb = {
		.bound = ipc_bound,
	},
};

static void setup_ipc(void)
{
	const struct device *ipc0 = DEVICE_DT_GET(DT_NODELABEL(ipc1));
	int ret;

	if (!device_is_ready(ipc0)) {
		printf("IPC device not ready\n");
		return;
	}

	ret = ipc_service_open_instance(ipc0);
	if (ret < 0 && ret != -EALREADY) {
		printf("ipc_service_open_instance failed: %d\n", ret);
		return;
	}

	ret = ipc_service_register_endpoint(ipc0, &led_sync_ept, &led_sync_ept_cfg);
	if (ret < 0) {
		printf("ipc_service_register_endpoint failed: %d\n", ret);
		return;
	}

	k_sem_take(&ipc_bound_sem, K_MSEC(2000));
}

int main(void)
{
	int ret;
	bool led_state = true;
	uint8_t sync_state;

	setup_ipc();

	if (!gpio_is_ready_dt(&led)) {
		return 0;
	}

	ret = gpio_pin_configure_dt(&led, GPIO_OUTPUT_ACTIVE);
	if (ret < 0) {
		return 0;
	}

	while (1) {
		ret = gpio_pin_toggle_dt(&led);
		if (ret < 0) {
			return 0;
		}

		led_state = !led_state;
		printf("LED state: %s\n", led_state ? "ON" : "OFF");

		if (ipc_ready) {
			sync_state = led_state ? 1U : 0U;
			(void)ipc_service_send(&led_sync_ept, &sync_state, sizeof(sync_state));
		}

		k_msleep(SLEEP_TIME_MS);
	}
	return 0;
}
