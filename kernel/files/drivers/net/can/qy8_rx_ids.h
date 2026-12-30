/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QY8_RX_IDS_H
#define QY8_RX_IDS_H

#include <linux/can.h>
#include <linux/moduleparam.h>

/*
 * The parameter core serializes set/get. Parse into scratch space because
 * the standard array setter can leave a partial list on error.
 */
static int qy8_set_rx_ids(const char *val, const struct kernel_param *kp)
{
	struct kernel_param staged = *kp;
	struct kparam_array array = *kp->arr;
	u16 ids[60];
	unsigned int count, i, j;
	int ret;

	if (array.max > ARRAY_SIZE(ids))
		return -EINVAL;
	array.elem = ids;
	array.num = &count;
	staged.arr = &array;
	ret = param_array_ops.set(val, &staged);
	if (ret)
		return ret;

	for (i = 0; i < count; i++) {
		if (ids[i] > CAN_SFF_MASK)
			return -EINVAL;
		for (j = 0; j < i; j++)
			if (ids[i] == ids[j])
				return -EINVAL;
	}
	memcpy(kp->arr->elem, ids, count * sizeof(*ids));
	*kp->arr->num = count;
	return 0;
}

static int qy8_get_rx_ids(char *buf, const struct kernel_param *kp)
{
	return param_array_ops.get(buf, kp);
}

static const struct kernel_param_ops qy8_rx_ops = {
	.set = qy8_set_rx_ids,
	.get = qy8_get_rx_ids,
};

/* Keep one list for the whole open, including IRQs and sleeping requests. */
static unsigned int qy8_snapshot_ids(const struct kparam_array *array, u16 *ids)
{
	unsigned int count;

	kernel_param_lock(THIS_MODULE);
	count = *array->num;
	memcpy(ids, array->elem, count * sizeof(*ids));
	kernel_param_unlock(THIS_MODULE);
	return count;
}

#endif
