#include <errno.h>
#include <stddef.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>

#include <zephyr/ipc/ipc_service.h>

#include <zephyr/net_buf.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/hci.h>
#include <zephyr/bluetooth/buf.h>
#include <zephyr/bluetooth/hci_raw.h>

#include <zephyr/drivers/gpio.h>
#include <zephyr/sys/printk.h>

#define HCI_IPC_CMD 0x01
#define HCI_IPC_ACL 0x02
#define HCI_IPC_EVT 0x04
#define HCI_IPC_ISO 0x05

#define LED1_NODE DT_NODELABEL(led1)

#if !DT_NODE_HAS_STATUS(LED1_NODE, okay)
#error "Unsupported board: LED1 node is not available"
#endif

static struct ipc_ept hci_ept;
static struct ipc_ept led_sync_ept;

static K_THREAD_STACK_DEFINE(tx_thread_stack, CONFIG_BT_HCI_TX_STACK_SIZE);
static struct k_thread tx_thread_data;

static K_FIFO_DEFINE(tx_queue);
static K_SEM_DEFINE(hci_ipc_bound_sem, 0, 1);
static K_SEM_DEFINE(led_ipc_bound_sem, 0, 1);

static const struct gpio_dt_spec led = GPIO_DT_SPEC_GET(LED1_NODE, gpios);
static volatile uint8_t requested_led_state;
static volatile bool update_pending;

static struct net_buf *hci_ipc_cmd_recv(uint8_t *data, size_t remaining)
{
	struct bt_hci_cmd_hdr *hdr = (void *)data;
	struct net_buf *buf;

	if (remaining < sizeof(*hdr)) {
		return NULL;
	}

	buf = bt_buf_get_tx(BT_BUF_CMD, K_NO_WAIT, hdr, sizeof(*hdr));
	if (buf == NULL) {
		return NULL;
	}

	data += sizeof(*hdr);
	remaining -= sizeof(*hdr);

	if (remaining != hdr->param_len || remaining > net_buf_tailroom(buf)) {
		net_buf_unref(buf);
		return NULL;
	}

	net_buf_add_mem(buf, data, remaining);
	return buf;
}

static struct net_buf *hci_ipc_acl_recv(uint8_t *data, size_t remaining)
{
	struct bt_hci_acl_hdr *hdr = (void *)data;
	struct net_buf *buf;

	if (remaining < sizeof(*hdr)) {
		return NULL;
	}

	buf = bt_buf_get_tx(BT_BUF_ACL_OUT, K_NO_WAIT, hdr, sizeof(*hdr));
	if (buf == NULL) {
		return NULL;
	}

	data += sizeof(*hdr);
	remaining -= sizeof(*hdr);

	if (remaining != sys_le16_to_cpu(hdr->len) || remaining > net_buf_tailroom(buf)) {
		net_buf_unref(buf);
		return NULL;
	}

	net_buf_add_mem(buf, data, remaining);
	return buf;
}

static struct net_buf *hci_ipc_iso_recv(uint8_t *data, size_t remaining)
{
	struct bt_hci_iso_hdr *hdr = (void *)data;
	struct net_buf *buf;

	if (remaining < sizeof(*hdr)) {
		return NULL;
	}

	buf = bt_buf_get_tx(BT_BUF_ISO_OUT, K_NO_WAIT, hdr, sizeof(*hdr));
	if (buf == NULL) {
		return NULL;
	}

	data += sizeof(*hdr);
	remaining -= sizeof(*hdr);

	if (remaining != bt_iso_hdr_len(sys_le16_to_cpu(hdr->len)) ||
	    remaining > net_buf_tailroom(buf)) {
		net_buf_unref(buf);
		return NULL;
	}

	net_buf_add_mem(buf, data, remaining);
	return buf;
}

static void hci_ipc_rx(uint8_t *data, size_t len)
{
	uint8_t pkt_indicator;
	struct net_buf *buf = NULL;
	size_t remaining = len;

	if (remaining < 1U) {
		return;
	}

	pkt_indicator = *data++;
	remaining -= 1U;

	switch (pkt_indicator) {
	case HCI_IPC_CMD:
		buf = hci_ipc_cmd_recv(data, remaining);
		break;
	case HCI_IPC_ACL:
		buf = hci_ipc_acl_recv(data, remaining);
		break;
	case HCI_IPC_ISO:
		buf = hci_ipc_iso_recv(data, remaining);
		break;
	default:
		break;
	}

	if (buf != NULL) {
		k_fifo_put(&tx_queue, buf);
	}
}

static void tx_thread(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	while (1) {
		struct net_buf *buf = k_fifo_get(&tx_queue, K_FOREVER);
		if (bt_send(buf) != 0) {
			net_buf_unref(buf);
		}
		k_yield();
	}
}

static void hci_ipc_send(struct net_buf *buf)
{
	int ret;

	do {
		ret = ipc_service_send(&hci_ept, buf->data, buf->len);
		if (ret < 0) {
			k_yield();
		}
	} while (ret < 0);

	net_buf_unref(buf);
}

static void hci_ept_bound(void *priv)
{
	ARG_UNUSED(priv);
	k_sem_give(&hci_ipc_bound_sem);
}

static void hci_ept_recv(const void *data, size_t len, void *priv)
{
	ARG_UNUSED(priv);
	hci_ipc_rx((uint8_t *)data, len);
}

static struct ipc_ept_cfg hci_ept_cfg = {
	.name = "nrf_bt_hci",
	.cb = {
		.bound = hci_ept_bound,
		.received = hci_ept_recv,
	},
};

static void led_ept_bound(void *priv)
{
	ARG_UNUSED(priv);
	k_sem_give(&led_ipc_bound_sem);
}

static void led_ept_recv(const void *data, size_t len, void *priv)
{
	ARG_UNUSED(priv);

	if (len >= 1U) {
		requested_led_state = ((const uint8_t *)data)[0] ? 1U : 0U;
		update_pending = true;
	}
}

static struct ipc_ept_cfg led_sync_ept_cfg = {
	.name = "led_sync",
	.cb = {
		.bound = led_ept_bound,
		.received = led_ept_recv,
	},
};

static void setup_led_sync_endpoint(void)
{
	/* Separate ipc1 endpoint carries app->net LED state sync messages. */
	const struct device *ipc_led_instance = DEVICE_DT_GET(DT_NODELABEL(ipc1));
	int err;

	if (!gpio_is_ready_dt(&led)) {
		printk("[CPUNET] LED1 GPIO not ready\n");
		return;
	}

	if (gpio_pin_configure_dt(&led, GPIO_OUTPUT_ACTIVE) < 0) {
		printk("[CPUNET] LED1 configure failed\n");
		return;
	}

	if (!device_is_ready(ipc_led_instance)) {
		printk("[CPUNET] ipc1 not ready\n");
		return;
	}

	err = ipc_service_open_instance(ipc_led_instance);
	if (err < 0 && err != -EALREADY) {
		printk("[CPUNET] ipc1 open failed: %d\n", err);
		return;
	}

	err = ipc_service_register_endpoint(ipc_led_instance, &led_sync_ept, &led_sync_ept_cfg);
	if (err < 0) {
		printk("[CPUNET] led endpoint register failed: %d\n", err);
		return;
	}

	(void)k_sem_take(&led_ipc_bound_sem, K_MSEC(2000));
	printk("[CPUNET] LED sync endpoint ready\n");
}

int main(void)
{
	int err;
	const struct device *hci_ipc_instance = DEVICE_DT_GET(DT_CHOSEN(zephyr_bt_hci_ipc));
	static K_FIFO_DEFINE(rx_queue);

	printk("[CPUNET] net_blinky + hci_ipc start\n");

	bt_enable_raw(&rx_queue);

	k_thread_create(&tx_thread_data, tx_thread_stack,
			K_THREAD_STACK_SIZEOF(tx_thread_stack), tx_thread,
			NULL, NULL, NULL, K_PRIO_COOP(7), 0, K_NO_WAIT);
	k_thread_name_set(&tx_thread_data, "HCI ipc TX");

	err = ipc_service_open_instance(hci_ipc_instance);
	if (err < 0 && err != -EALREADY) {
		printk("[CPUNET] hci ipc open failed: %d\n", err);
		return 0;
	}

	err = ipc_service_register_endpoint(hci_ipc_instance, &hci_ept, &hci_ept_cfg);
	if (err < 0) {
		printk("[CPUNET] hci endpoint register failed: %d\n", err);
		return 0;
	}

	k_sem_take(&hci_ipc_bound_sem, K_FOREVER);
	printk("[CPUNET] HCI endpoint ready\n");

	setup_led_sync_endpoint();

	while (1) {
		/* Service host/controller traffic and LED sync in one net-core loop. */
		struct net_buf *buf = k_fifo_get(&rx_queue, K_MSEC(10));

		if (buf != NULL) {
			hci_ipc_send(buf);
		}

		if (update_pending) {
			update_pending = false;
			(void)gpio_pin_set_dt(&led, requested_led_state);
		}
	}

	return 0;
}
