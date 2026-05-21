#include <stdio.h>
#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/device.h>
#include <zephyr/ipc/ipc_service.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/hci.h>
#include <zephyr/settings/settings.h>
#include <bluetooth/services/nus.h>

#define SLEEP_TIME_MS   1000

#define LED0_NODE DT_ALIAS(led0)
static const struct gpio_dt_spec led = GPIO_DT_SPEC_GET(LED0_NODE, gpios);

static K_SEM_DEFINE(ipc_bound_sem, 0, 1);
static struct ipc_ept led_sync_ept;
static bool ipc_ready;
static struct bt_conn *current_conn;
static struct k_work_delayable adv_work;

static const struct bt_data ad[] = {
	BT_DATA_BYTES(BT_DATA_FLAGS, (BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR)),
	BT_DATA(BT_DATA_NAME_COMPLETE, CONFIG_BT_DEVICE_NAME,
		(sizeof(CONFIG_BT_DEVICE_NAME) - 1)),
};

static const struct bt_data sd[] = {
	BT_DATA_BYTES(BT_DATA_UUID128_ALL, BT_UUID_NUS_VAL),
};

static void connected(struct bt_conn *conn, uint8_t err)
{
	if (err == 0U && current_conn == NULL) {
		current_conn = bt_conn_ref(conn);
		printf("BLE connected\n");
	}
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	ARG_UNUSED(reason);
	if (current_conn == conn) {
		bt_conn_unref(current_conn);
		current_conn = NULL;
		printf("BLE disconnected\n");
	}
}

BT_CONN_CB_DEFINE(conn_callbacks) = {
	.connected = connected,
	.disconnected = disconnected,
};

static void bt_recv_cb(struct bt_conn *conn, const uint8_t *const data, uint16_t len)
{
	if (len > 0U) {
		printf("NUS RX: %.*s\n", len, (const char *)data);
		(void)bt_nus_send(conn, data, len);
	}
}

static struct bt_nus_cb nus_cb = {
	.received = bt_recv_cb,
};

static void adv_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	int ret = bt_le_adv_start(BT_LE_ADV_CONN_FAST_1, ad, ARRAY_SIZE(ad), sd, ARRAY_SIZE(sd));

	if (ret == -EAGAIN) {
		/* Controller or identity is not ready yet; retry shortly. */
		(void)k_work_schedule(&adv_work, K_MSEC(200));
		return;
	}

	if (ret != 0) {
		printf("bt_le_adv_start failed: %d\n", ret);
		return;
	}

	printf("BLE NUS advertising\n");
}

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

static void setup_ble(void)
{
	int ret;

	ret = bt_enable(NULL);
	if (ret != 0) {
		printf("bt_enable failed: %d\n", ret);
		return;
	}

	if (IS_ENABLED(CONFIG_SETTINGS)) {
		settings_load();
	}

	ret = bt_nus_init(&nus_cb);
	if (ret != 0) {
		printf("bt_nus_init failed: %d\n", ret);
		return;
	}

	k_work_init_delayable(&adv_work, adv_work_handler);
	(void)k_work_schedule(&adv_work, K_NO_WAIT);
}

int main(void)
{
	int ret;
	bool led_state = true;
	uint8_t sync_state;

	setup_ipc();
	setup_ble();

	if (!gpio_is_ready_dt(&led)) {
		return 0;
	}

	ret = gpio_pin_configure_dt(&led, GPIO_OUTPUT_ACTIVE);
	if (ret < 0) {
		return 0;
	}

	while (1) {
		char msg[24];
		int len;

		ret = gpio_pin_toggle_dt(&led);
		if (ret < 0) {
			return 0;
		}

		led_state = !led_state;
		// printf("LED state: %s\n", led_state ? "ON" : "OFF");

		if (ipc_ready) {
			sync_state = led_state ? 1U : 0U;
			(void)ipc_service_send(&led_sync_ept, &sync_state, sizeof(sync_state));
		}

		if (current_conn != NULL) {
			len = snprintk(msg, sizeof(msg), "LED:%s\n", led_state ? "ON" : "OFF");
			if (len > 0) {
				(void)bt_nus_send(current_conn, (const uint8_t *)msg, len);
			}
		}

		k_msleep(SLEEP_TIME_MS);
	}
	return 0;
}
