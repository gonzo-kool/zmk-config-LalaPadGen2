/*
 * ZMK (zmkfirmware/zmk#3522): 左右以外の接続(PC など)が切れると、電池残量 0 の
 * イベントが source=(uint8_t)-EINVAL で届き、配列の範囲外に書き込まれる。それを捨てる。
 */
#include <errno.h>
#include <zephyr/kernel.h>
#include <zmk/split/central.h>
#include <zmk/split/transport/central.h>

int __real_zmk_split_transport_central_peripheral_event_handler(
	const struct zmk_split_transport_central *transport, uint8_t source,
	struct zmk_split_transport_peripheral_event ev);

int __wrap_zmk_split_transport_central_peripheral_event_handler(
	const struct zmk_split_transport_central *transport, uint8_t source,
	struct zmk_split_transport_peripheral_event ev)
{
	if (ev.type == ZMK_SPLIT_TRANSPORT_PERIPHERAL_EVENT_TYPE_BATTERY_EVENT &&
	    source >= ZMK_SPLIT_CENTRAL_PERIPHERAL_COUNT) {
		return -EINVAL;
	}
	return __real_zmk_split_transport_central_peripheral_event_handler(transport, source, ev);
}
