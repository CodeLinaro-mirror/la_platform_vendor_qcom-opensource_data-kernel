/*
 * SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) 2022-2025 Qualcomm Innovation Center, Inc. All rights reserved.
 */
#include <linux/clk.h>
#include <linux/compat.h>
#include <linux/device.h>
#include <linux/dmapool.h>
#include <linux/fs.h>
#include <linux/genalloc.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/rbtree.h>
#include <linux/uaccess.h>
#include <linux/interrupt.h>
#include <linux/interconnect.h>
#include <linux/netdevice.h>
#include <linux/delay.h>
#include <linux/msm_gsi.h>
#include <linux/time.h>
#include <linux/hashtable.h>
#include <linux/jhash.h>
#include <linux/pci.h>
#include <soc/qcom/subsystem_restart.h>
#include <soc/qcom/subsystem_notif.h>
#include <linux/soc/qcom/smem.h>
#include <linux/remoteproc/qcom_rproc.h>
#include <linux/qcom_scm.h>
#include <asm/cacheflush.h>
#include <linux/soc/qcom/smem_state.h>
#include <linux/of_irq.h>
#include <linux/ctype.h>
#include <linux/of_address.h>
#include <linux/qcom_scm.h>
#include <linux/soc/qcom/mdt_loader.h>
#include <linux/panic_notifier.h>

#include "ecpri_dma_i.h"
#include "ecpri_dma_interrupts.h"
#include "ecpri_dma_dp.h"
#include "ecpri_dma_debugfs.h"
#include "ecpri_dma_utils.h"
#include "ecpri_dma_eth_client.h"
#include "ecpri_dma_mhi_client.h"
#include "dmahal.h"
#include "ecpri_dma_reg_dump.h"
#include "ecpri_dma_qmi_service.h"

#define ECPRI_DMA_GSI_CHANNEL_STOP_SLEEP_MIN_USEC (3000)
#define ECPRI_DMA_GSI_CHANNEL_STOP_SLEEP_MAX_USEC (5000)
#define ECPRI_DMA_DIRVER_ADDRESS_BYTES (4)

int ecpri_dma_plat_drv_probe(struct platform_device *pdev_p);
int ecpri_dma_smmu_plat_drv_probe(struct platform_device *pdev_p);
static int ecpri_dma_lcl_mdm_ssr_notifier_cb(struct notifier_block* this,
	unsigned long code, void* data);

static const struct of_device_id ecpri_dma_plat_drv_match[] = {
	{.compatible = "qcom,ecpri-dma", },
	{}
};

static const struct of_device_id ecpri_dma_smmu_plat_drv_match[] = {
	{.compatible = "qcom,ecpri-dma-smmus", },
	{}
};

static const struct of_device_id ecpri_dma_smmu_gen_plat_drv_match[] = {
	{.compatible = "qcom,ecpri-dma-smmu-gen-cb", },
	{}
};

static const struct of_device_id ecpri_dma_smmu_eth_plat_drv_match[] = {
	{.compatible = "qcom,ecpri-dma-smmu-eth-cb", },
	{}
};

static const struct of_device_id ecpri_dma_smmu_mhi_plat_drv_match[] = {
	{.compatible = "qcom,ecpri-dma-smmu-mhi-cb", },
	{}
};

static const struct dev_pm_ops ecpri_dma_pm_ops = {
	.suspend_late = ecpri_dma_ap_suspend,
	.resume_early = ecpri_dma_ap_resume,
};

static struct platform_driver ecpri_dma_plat_drv = {
	.probe = ecpri_dma_plat_drv_probe,
	.driver = {
		.name = DRV_NAME,
		.pm = &ecpri_dma_pm_ops,
		.of_match_table = ecpri_dma_plat_drv_match,
	},
};

static struct platform_driver ecpri_dma_smmu_gen_plat_drv = {
	.probe = ecpri_dma_smmu_plat_drv_probe,
	.driver = {
		.name = DRV_SMMU_GEN_NAME,
		.of_match_table = ecpri_dma_smmu_gen_plat_drv_match,
	},
};

static struct platform_driver ecpri_dma_smmu_eth_plat_drv = {
	.probe = ecpri_dma_smmu_plat_drv_probe,
	.driver = {
		.name = DRV_SMMU_ETH_NAME,
		.of_match_table = ecpri_dma_smmu_eth_plat_drv_match,
	},
};

static struct platform_driver ecpri_dma_smmu_mhi_plat_drv = {
	.probe = ecpri_dma_smmu_plat_drv_probe,
	.driver = {
		.name = DRV_SMMU_MHI_NAME,
		.of_match_table = ecpri_dma_smmu_mhi_plat_drv_match,
	},
};

static struct platform_driver ecpri_dma_smmu_plat_drv = {
	.probe = ecpri_dma_smmu_plat_drv_probe,
	.driver = {
		.name = DRV_SMMU_NAME,
		.of_match_table = ecpri_dma_smmu_plat_drv_match,
	},
};

static struct notifier_block ecpri_dma_lcl_mdm_ssr_notifier = {
	.notifier_call = ecpri_dma_lcl_mdm_ssr_notifier_cb,
};

static struct {
	bool present[ECPRI_DMA_SMMU_CB_MAX];
	bool arm_smmu;
	bool use_64_bit_dma_mask;
	u32 ecpri_dma_base;
	u32 ecpri_dma_size;
} smmu_info;

static struct ecpri_dma_smmu_cb_ctx ecpri_dma_smmu_cb[ECPRI_DMA_SMMU_CB_MAX];
static struct ecpri_dma_plat_drv_res ecpri_dma_res = { 0, };

struct ecpri_dma_context *ecpri_dma_ctx = NULL;
/* ecpri_dma_i.h is included in ecpri_dma_client modules and ecpri_dma_ctx is
 * declared as extern in ecpri_dma_i.h. So export ecpri_dma_ctx variable
 * to be visible to ecpri_dma_client module.
*/
EXPORT_SYMBOL(ecpri_dma_ctx);

/**
 * dma_assert() - general function for assertion
 */
void ecpri_dma_assert(void)
{
	pr_err("DMA: unrecoverable error has occurred, asserting\n");
	BUG();
}
EXPORT_SYMBOL(ecpri_dma_assert);

/**
 * ecpri_dma_ap_suspend() - suspend callback for runtime_pm
 * @dev: pointer to device
 *
 */
int ecpri_dma_ap_suspend(struct device *dev)
{
	return 0;
}

/**
 * ecpri_dma_ap_resume() - resume callback for runtime_pm
 * @dev: pointer to device
 *
 * This callback will be invoked by the runtime_pm framework when an AP resume
 * operation is invoked.
 *
 * Always returns 0 since resume should always succeed.
 */
int ecpri_dma_ap_resume(struct device *dev)
{
	return 0;
}

/**
 * ecpri_dma_get_smmu_ctx()- Return smmu context for the given cb_type
 *
 * Return value: pointer to smmu context address
 */
struct ecpri_dma_smmu_cb_ctx *ecpri_dma_get_smmu_ctx(
	enum ecpri_dma_smmu_cb_type cb_type)
{
	return &ecpri_dma_smmu_cb[cb_type];
}

static int ecpri_dma_smmu_cb_probe(struct device *dev,
  					enum ecpri_dma_smmu_cb_type cb_type)
{
	struct ecpri_dma_smmu_cb_ctx *cb =
		ecpri_dma_get_smmu_ctx(cb_type);

	int bypass = 0;
	u32 iova_ap_mapping[ECPRI_DMA_DIRVER_ADDRESS_BYTES];
	bool is_64_bit_addressing;

	if (ECPRI_DMA_SMMU_CB_MAX == cb_type) {
		DMAERR("Ileagal value passed to context bank type \n");
		return -EINVAL;
	}

	DMADBG("AP CB PROBE dev=%px\n", dev);

	/* Check if 64 or 32 bit addressing is used */
	is_64_bit_addressing = of_property_read_bool(dev->of_node,
		"qcom,use-64-bit-dma-mask");

	if (is_64_bit_addressing) {
		if (dma_set_mask(dev, DMA_BIT_MASK(64)) ||
			dma_set_coherent_mask(dev, DMA_BIT_MASK(64))) {
			DMAERR("DMA set 64bit mask failed\n");
			return -EOPNOTSUPP;
		}
	} else {
		if (dma_set_mask(dev, DMA_BIT_MASK(32)) ||
			dma_set_coherent_mask(dev, DMA_BIT_MASK(32))) {
			DMAERR("DMA set 32bit mask failed\n");
			return -EOPNOTSUPP;
		}
	}

	DMADBG("AP CB PROBE dev=%px retrieving IOMMU mapping\n", dev);

	cb->iommu_domain = iommu_get_domain_for_dev(dev);
	if (IS_ERR_OR_NULL(cb->iommu_domain)) {
		DMAERR("could not get iommu domain\n");
		return -EINVAL;
	}

	DMADBG("AP CB PROBE mapping retrieved\n");

	cb->is_cache_coherent = of_property_read_bool(dev->of_node,
		"dma-coherent");
	cb->dev = dev;
	cb->valid = true;

	cb->va_start = cb->va_end = cb->va_size = 0;
	if (of_property_read_u32_array(dev->of_node,
		 "qcom,iommu-dma-addr-pool",
		 iova_ap_mapping, ECPRI_DMA_DIRVER_ADDRESS_BYTES) == 0) {

		cb->va_start = iova_ap_mapping[1] +
			 ((u64)iova_ap_mapping[0] << 32);

		cb->va_size = iova_ap_mapping[3] +
			 ((u64)iova_ap_mapping[2] << 32);

		cb->va_end = cb->va_start + cb->va_size;
	}

	DMADBG("AP CB PROBE dev=%px va_start=0x%x va_size=0x%x\n",
		dev, cb->va_start, cb->va_size);

	/*
	 * Prior to these calls to iommu_domain_get_attr(), these
	 * attributes were set in this function relative to dtsi values
	 * defined for this driver.  In other words, if corresponding ecpri_dma
	 * driver owned values were found in the dtsi, they were read and
	 * set here.
	 *
	 * In this new world, the developer will use iommu owned dtsi
	 * settings to set them there.  This new logic below, simply
	 * checks to see if they've been set in dtsi.  If so, the logic
	 * further below acts accordingly...
	 */
	/* TODO: Uncomment once iommu_domain_get_attr API is added for Lassen
	iommu_domain_get_attr(cb->iommu_domain, DOMAIN_ATTR_S1_BYPASS, &bypass);
	iommu_domain_get_attr(cb->iommu_domain, DOMAIN_ATTR_FAST, &fast);
	DMADBG("AP CB PROBE dev=%px DOMAIN ATTRS bypass=%d fast=%d\n",
		dev, bypass, fast);
	*/

	ecpri_dma_ctx->s1_bypass_arr[cb_type] = (bypass != 0);

	smmu_info.present[cb_type] = true;
	ecpri_dma_ctx->num_smmu_cb_probed++;

	return 0;
}

static int ecpri_dma_panic_notifier(struct notifier_block *this,
	unsigned long event, void *ptr)
{
	if (ecpri_dma_ctx != NULL) {
		if (ecpri_dma_ctx->is_device_crashed)
			return NOTIFY_DONE;
	}

	ecpri_dma_save_registers();

	return NOTIFY_DONE;
}

static struct notifier_block ecpri_dma_panic_blk = {
	.notifier_call = ecpri_dma_panic_notifier,
	/* DMA panic handler needs to run before modem shuts down */
	.priority = INT_MAX,
};

static void ecpri_dma_register_panic_hdlr(void)
{
	atomic_notifier_chain_register(&panic_notifier_list,
		&ecpri_dma_panic_blk);
}

static void ecpri_dma_unregister_panic_hdlr(void)
{
	atomic_notifier_chain_unregister(&panic_notifier_list,
		&ecpri_dma_panic_blk);
}

static void ecpri_dma_notify_dma_ready(void)
{
	struct ecpri_dma_ready_cb_wrapper *entry;
	struct ecpri_dma_ready_cb_wrapper *next;
	ecpri_hwio_def_ecpri_spare_reg_u spare_reg;
	int ret = 0;

	DMADBG("Notify that DMA driver is ready\n");
	mutex_lock(&ecpri_dma_ctx->lock);
	if (!ecpri_dma_is_ready()) {
		DMAERR("Cannot notify that DMA driver is ready\n");
		mutex_unlock(&ecpri_dma_ctx->lock);
		return;
	}

	list_for_each_entry_safe(entry, next,
		&ecpri_dma_ctx->ecpri_dma_ready_cb_list, link)
	{
		if (entry->info.notify) {
			entry->info.notify(entry->info.userdata);
			DMADBG("Invoked CB function %ps address %pf\n",
				entry->info.notify, entry->info.notify);
		}
		/* remove from list once notify is done */
		list_del(&entry->link);
		kfree(entry);
	}

	/* Trigger Q6 init without QMI */
	spare_reg.value = ECPRI_DMA_GET_HW_FLAVOR();
	ecpri_dma_hal_write_reg(
		ECPRI_SPARE_REG, spare_reg.value);

	/* Trigger QMI message */
	ecpri_dma_qmi_send_q6_msg();

	mutex_unlock(&ecpri_dma_ctx->lock);

	DMADBG("Written to SPARE_REG to trigger Q6 init\n");

	// If MHI is expected, provide it with MHI OPs
	if (ecpri_dma_ctx->hw_flavor == ECPRI_HW_FLAVOR_DU_PCIE)
	{
		ret = ecpri_dma_mhi_provide_ops();
		if (ret)
		{
			DMAERR("Failed to provide MHI driver with OPS struct\n");
		}
	}

	DMADBG("Finished DMA ready notify\n");
}

static void ecpri_dma_gsi_notify_cb(struct gsi_per_notify *notify)
{
	/*
	 * These values are reported by hardware. Any error indicates
	 * hardware unexpected state.
	 */
	switch (notify->evt_id) {
	case GSI_PER_EVT_GLOB_ERROR:
		DMAERR("Got GSI_PER_EVT_GLOB_ERROR\n");
		DMAERR("Err_desc = 0x%04x\n", notify->data.err_desc);
		break;
	case GSI_PER_EVT_GLOB_GP1:
		DMAERR("Got GSI_PER_EVT_GLOB_GP1\n");
		ecpri_dma_assert();
		break;
	case GSI_PER_EVT_GLOB_GP2:
		DMAERR("Got GSI_PER_EVT_GLOB_GP2\n");
		ecpri_dma_assert();
		break;
	case GSI_PER_EVT_GLOB_GP3:
		DMAERR("Got GSI_PER_EVT_GLOB_GP3\n");
		ecpri_dma_assert();
		break;
	case GSI_PER_EVT_GENERAL_BREAK_POINT:
		DMAERR("Got GSI_PER_EVT_GENERAL_BREAK_POINT\n");
		break;
	case GSI_PER_EVT_GENERAL_BUS_ERROR:
		DMAERR("Got GSI_PER_EVT_GENERAL_BUS_ERROR\n");
		ecpri_dma_assert();
		break;
	case GSI_PER_EVT_GENERAL_CMD_FIFO_OVERFLOW:
		DMAERR("Got GSI_PER_EVT_GENERAL_CMD_FIFO_OVERFLOW\n");
		ecpri_dma_assert();
		break;
	case GSI_PER_EVT_GENERAL_MCS_STACK_OVERFLOW:
		DMAERR("Got GSI_PER_EVT_GENERAL_MCS_STACK_OVERFLOW\n");
		ecpri_dma_assert();
		break;
	default:
		DMAERR("Received unexpected evt: %d\n",
			notify->evt_id);
		ecpri_dma_assert();
	}
}

/**
 * ecpri_dma_active_clks_status() - update the current msm bus clock vote
 * status
 */
int ecpri_dma_active_clks_status(void)
{
	return 1;
}

static void ecpri_dma_handle_gsi_differ_irq(void)
{
	return;
}

static void ecpri_dma_exception_replenish_work(struct work_struct *work)
{
	int ret = 0;
	unsigned long flags;
	struct ecpri_dma_endp_context *ep;
	struct ecpri_dma_exception_replenish_work_wrap *work_data =
		container_of(work,
			     struct ecpri_dma_exception_replenish_work_wrap,
			     replenish_work);

	spin_lock_irqsave(&ecpri_dma_ctx->exception_ctx.exception_spinlock, flags);
	ep = &ecpri_dma_ctx->
		endp_ctx[ecpri_dma_ctx->exception_ctx.exception_endp.gsi_id]
		[ecpri_dma_ctx->exception_ctx.exception_endp.endp_id];

	DMADBG("replenish %d credits to exception\n",
	       work_data->num_to_replenish);

	ret = ecpri_dma_dp_exception_replenish(ep,
					       work_data->num_to_replenish);
	if (ret) {
		DMAERR("Failed to replenish exception endp\n");
		kfree(work_data);
		spin_unlock_irqrestore(&ecpri_dma_ctx->exception_ctx.exception_spinlock, flags);
		return;
	}
	spin_unlock_irqrestore(&ecpri_dma_ctx->exception_ctx.exception_spinlock, flags);

	kfree(work_data);

	DMADBG("Exception pipe is ready, driver is ready \n");

	mutex_lock(&ecpri_dma_ctx->lock);
	ecpri_dma_ctx->dma_initialization_complete = true;
	mutex_unlock(&ecpri_dma_ctx->lock);

	ecpri_dma_notify_dma_ready();
}

static int ecpri_dma_alloc_exception_endp(void)
{
	const struct dma_gsi_ep_config *gsi_ep_cfg;
	struct ecpri_dma_endp_context *ep;
	struct ecpri_dma_exception_replenish_work_wrap *work;
	bool found_exception = false;
	int ret = 0;
	int endp_id, gsi_id, i;

	for (gsi_id = 0; gsi_id < ECPRI_DMA_GSI_NUM_MAX; gsi_id++) {
		for (endp_id = 0; endp_id < ECPRI_DMA_ENDP_NUM_MAX; endp_id++) {
			if ((*ecpri_dma_ctx->endp_map)[gsi_id][endp_id].valid &&
				(*ecpri_dma_ctx->endp_map)[gsi_id][endp_id].is_exception) {
				if (found_exception == true) {
					DMAERR("One exception endp is expected\n");
					ecpri_dma_assert();
				}

				gsi_ep_cfg = &(*ecpri_dma_ctx->endp_map)[gsi_id][endp_id];
				ep = &ecpri_dma_ctx->endp_ctx[gsi_id][endp_id];
				DMADBG("Exception endp is ENDP# %d GSI#%d\n", endp_id, gsi_id);

				ep->gsi_ep_cfg = gsi_ep_cfg;
				if (ep->valid) {
					DMAERR("EP %d already allocated.\n", endp_id);
					goto fail_gen;
				}

				work = kzalloc(
					sizeof(struct ecpri_dma_exception_replenish_work_wrap),
					GFP_ATOMIC);
				if (!work) {
					DMAERR("failed to alloc ecpri_dma_exception_replenish_work\n");
					ret = -ENOMEM;
					goto fail_gen;
				}

				INIT_WORK(&work->replenish_work,
					ecpri_dma_exception_replenish_work);

				INIT_LIST_HEAD(&ep->available_outstanding_pkts_list);
				INIT_LIST_HEAD(&ep->completed_pkt_list);
				INIT_LIST_HEAD(&ep->outstanding_pkt_list);
				spin_lock_init(&ep->spinlock);

				tasklet_init(&ep->tasklet, ecpri_dma_dp_tasklet_exception_notify,
					(unsigned long)ep);

					/* Configure endp GSI params */
					ep->valid = true;
					ep->endp_id = endp_id;
					ep->gsi_id = gsi_id;
					ep->ring_length = ECPRI_DMA_EXCEPTION_RING_SIZE;
					ep->int_modt = ECPRI_DMA_EXCEPTION_ENDP_MODT;
					ep->int_modc = ECPRI_DMA_EXCEPTION_ENDP_MODC;
					DMADBG("Exception ENDP %d GSI %d: moderation timer(int_modt)=%u ticks, counter(int_modc)=%u pkts, ring_len=%d\n",
						endp_id, gsi_id, ep->int_modt, ep->int_modc, ep->ring_length);
					ep->buff_size = ECPRI_DMA_EXCEPTION_ENDP_BUFF_SIZE;
				ep->page_order = get_order(ep->buff_size);
				ep->is_over_pcie = false;

				ep->notify_comp =
					ecpri_dma_dp_exception_endp_notify_completion;

				ep->cb_ptr = ecpri_dma_get_smmu_ctx(ECPRI_DMA_SMMU_CB_ETH);

				/* Verify context bank */
				if (NULL == ep->cb_ptr) {
					DMAERR("Context bank not assigned\n");
					ecpri_dma_assert();
				}

				ret = ecpri_dma_gsi_setup_channel(ep);
				if (ret) {
					DMAERR("Failed to setup GSI channel\n");
					goto fail_gen;
				}

				ret = gsi_start_channel(ep->gsi_chan_hdl);
				if (ret != GSI_STATUS_SUCCESS) {
					DMAERR("gsi_start_channel failed res=%d ep=%d.\n",
						ret, endp_id);
					goto fail_start;
				}
				DMADBG("Exception endp (ep: %d) allocated and started\n",
					endp_id);

				ep->available_outstanding_pkts_cache = kmem_cache_create(
					"DMA_OUTSTANDING_PKTS_WRAPPER",
					sizeof(struct ecpri_dma_outstanding_pkt_wrapper), 0, 0, NULL);
				if (!ep->available_outstanding_pkts_cache) {
					DMAERR("DMA outstanding pkts wrapper cache create failed\n");
					ret = -ENOMEM;
					goto fail_out_cache;
				}

				/* Fill ring with credtis */
				work->num_to_replenish =
					ECPRI_DMA_EXCEPTION_RING_SIZE - 1;

				found_exception = true;

				/* Save exception ENDP id for easier future access */
				ecpri_dma_ctx->exception_ctx.exception_endp.endp_id = endp_id;
				ecpri_dma_ctx->exception_ctx.exception_endp.gsi_id = gsi_id;
				ecpri_dma_ctx->exception_ctx.ep = ep;
				spin_lock_init(&ecpri_dma_ctx->exception_ctx.exception_spinlock);

				/* Allocate Exception packets and buffers */
				for (i = 0; i < ECPRI_DMA_EXCEPTION_RING_SIZE; i++) {
					ecpri_dma_ctx->exception_ctx.exception_pkts_arr[i] =
						&ecpri_dma_ctx->exception_ctx.exception_pkts[i];
					ecpri_dma_ctx->exception_ctx.exception_pkts[i].buffs =
						&ecpri_dma_ctx->exception_ctx.
						exception_buffs_ptr_arr[i];
					ecpri_dma_ctx->exception_ctx.
						exception_pkts[i].num_of_buffers = 1;

					ecpri_dma_ctx->exception_ctx.exception_buffs_ptr_arr[i] =
						&ecpri_dma_ctx->exception_ctx.exception_buffs[i];
					ecpri_dma_ctx->exception_ctx.
						exception_buffs[i].virt_base =
							dma_alloc_coherent(ep->cb_ptr->dev,

							ECPRI_DMA_DP_EXCEPTION_BUFF_SIZE,
							&(ecpri_dma_ctx->exception_ctx.
								exception_buffs[i].phys_base),
							GFP_KERNEL);

					if (!ecpri_dma_ctx->exception_ctx.
						exception_buffs[i].virt_base) {
						DMAERR("Failed to alloc exception pkt buffer\n");
						ecpri_dma_assert();
					}
					ecpri_dma_ctx->exception_ctx.exception_buffs[i].size =
						ECPRI_DMA_DP_EXCEPTION_BUFF_SIZE;
				}

				ecpri_dma_ctx->exception_ctx.exception_pkt_idx = 0;

				queue_work(ecpri_dma_ctx->exception_ctx.ecpri_dma_exception_wq,
					&work->replenish_work);
				break;
			}
		}
	}

	if(!found_exception) {
		DMAERR("Exception endp not found\n");
		return -EINVAL;
	}

	return ret;

fail_out_cache:
	gsi_stop_channel(ep->gsi_chan_hdl);
fail_start:
	gsi_dealloc_channel(ep->gsi_chan_hdl);
fail_gen:
	return ret;
}

int ecpri_dma_alloc_endp(struct ecpri_dma_ecpri_endp_alloc_params *params)
{
	const struct dma_gsi_ep_config *gsi_ep_cfg;
	struct ecpri_dma_endp_context *ep;
	int ret = 0;
	u32 gsi_id = params->gsi_id;
	int endp_id = params->endp_id;
	u32 ring_length = params->ring_length;
	struct ecpri_dma_moderation_config *mod_cfg = params->mod_cfg;
	bool is_over_pcie = params->is_over_pcie;
	client_notify_comp notify_comp = params->notify_comp;
	enum ecpri_dma_smmu_cb_type cb_to_use = params->cb_to_use;
	bool enable_tx_poll = params->enable_tx_poll;

	if(endp_id < 0 || endp_id >= ECPRI_DMA_ENDP_NUM_MAX ||
		gsi_id < 0 || gsi_id >= ECPRI_DMA_GSI_NUM_MAX || ring_length == 0 ||
		!mod_cfg) {
		DMAERR("Invalid params\n");
		return -EINVAL;
	}

	if (!(*ecpri_dma_ctx->endp_map)[gsi_id][endp_id].valid) {
		DMAERR("EP %d for GSI ID %d is not valid\n", endp_id, gsi_id);
		return -EINVAL;
	}

	ep = &ecpri_dma_ctx->endp_ctx[gsi_id][endp_id];
	if (ep->valid) {
		DMAERR("EP %d for GSI ID %d already allocated.\n", endp_id, gsi_id);
		return -EINVAL;
	}

	/* Assign context bank to endpoint */
	ep->cb_ptr = ecpri_dma_get_smmu_ctx(cb_to_use);

	/* Verify pointer */
	if (NULL == ep->cb_ptr) {
		DMAERR("CB pointer is NULL\n");
		ecpri_dma_assert();
	}

	gsi_ep_cfg = &(*ecpri_dma_ctx->endp_map)[gsi_id][endp_id];
	ep->gsi_ep_cfg = gsi_ep_cfg;

	INIT_LIST_HEAD(&ep->available_outstanding_pkts_list);
	INIT_LIST_HEAD(&ep->completed_pkt_list);
	INIT_LIST_HEAD(&ep->outstanding_pkt_list);
	spin_lock_init(&ep->spinlock);

	if (gsi_ep_cfg->dir == ECPRI_DMA_ENDP_DIR_SRC) {
		if (enable_tx_poll) {
			tasklet_init(&ep->tasklet, ecpri_dma_tasklet_tx_poll_irq,
				(unsigned long)ep);
		}
		else {
		tasklet_init(&ep->tasklet, ecpri_dma_tasklet_transmit_done,
			(unsigned long)ep);
		}
	} else {
		tasklet_init(&ep->tasklet, ecpri_dma_tasklet_rx_done,
			(unsigned long)ep);
	}

	/* Configure endp GSI params */
	ep->valid = true;
	ep->gsi_id = gsi_id;
	ep->endp_id = endp_id;
	ep->ring_length = ring_length;
	ep->int_modt = mod_cfg->moderation_timer_threshold;
	ep->int_modc = mod_cfg->moderation_counter_threshold;
	DMADBG("ENDP %d GSI %d: moderation timer(int_modt)=%u ticks (~%u us at 32KHz), counter(int_modc)=%u pkts\n",
		endp_id, gsi_id, ep->int_modt,
		(ep->int_modt * 1000) / 32,
		ep->int_modc);
	ep->is_over_pcie = is_over_pcie;

	ep->notify_comp = notify_comp;
	ep->enable_tx_poll = enable_tx_poll;
	ep->align_ring_mem = params->align_ring_mem;

	ret = ecpri_dma_gsi_setup_channel(ep);
	if (ret) {
		DMAERR("Failed to setup GSI channel\n");
		return ret;
	}
	DMADBG("ENDP %d for GSI ID %d is allocated\n", endp_id, gsi_id);

	ep->available_outstanding_pkts_cache = kmem_cache_create(
		"DMA_OUTSTANDING_PKTS_WRAPPER",
		sizeof(struct ecpri_dma_outstanding_pkt_wrapper), 0, 0, NULL);
	if (!ep->available_outstanding_pkts_cache) {
		DMAERR("DMA outstanding pkts wrapper cache create failed\n");
		ret = -ENOMEM;
		return ret;
	}

	return 0;
}

int ecpri_dma_reset_endp(struct ecpri_dma_endp_context *endp_cfg)
{
	int ret = 0;

	if (!endp_cfg->valid) {
		DMAERR("ENDP %d for GSI ID %d isn't valid and cannot be stopped\n",
			endp_cfg->endp_id, endp_cfg->gsi_id);
		return -EINVAL;
	}

	ret = ecpri_dma_gsi_reset_channel(endp_cfg);
	if (ret) {
		DMAERR("Reset ENDP %d for GSI ID %d failed with code %d\n",
			endp_cfg->endp_id, endp_cfg->gsi_id, ret);
		return ret;
	}

	return ret;
}

int ecpri_dma_stop_endp(struct ecpri_dma_endp_context *endp_cfg)
{
	int ret = 0;

	if(!endp_cfg->valid) {
		DMAERR("ENDP %d isn't valid and cannot be stopped\n", endp_cfg->endp_id);
		return -EINVAL;
	}

	DMADBG("Stopping ENDP %d for GSI ID %d \n",
				endp_cfg->endp_id, endp_cfg->gsi_id);

	if(endp_cfg->gsi_ep_cfg->dir == ECPRI_DMA_ENDP_DIR_DEST)
		ecpri_dma_qmi_service_send_ch_cmd_q6(
		endp_cfg,
		QMI_ECPRI_CH_CMD_TYPE_STOP_V01,
		ECPRI_DMA_QMI_MSG_SYNC,
		false);

	ret = ecpri_dma_gsi_stop_channel(endp_cfg);
	if (ret) {
		DMADBG("Stop ENDP %d for GSI ID %d failed with code %d\n",
			endp_cfg->endp_id, endp_cfg->gsi_id, ret);
		return ret;
	}

	if(endp_cfg->gsi_ep_cfg->dir == ECPRI_DMA_ENDP_DIR_SRC)
		ecpri_dma_qmi_service_send_ch_cmd_q6(
		endp_cfg,
		QMI_ECPRI_CH_CMD_TYPE_STOP_V01,
		ECPRI_DMA_QMI_MSG_ASYNC,
		false);

	/* sleep for short period to flush DMA */
	usleep_range(ECPRI_DMA_GSI_CHANNEL_STOP_SLEEP_MIN_USEC,
		ECPRI_DMA_GSI_CHANNEL_STOP_SLEEP_MAX_USEC);

	return ret;
}

int ecpri_dma_halt_q6_endps(enum ecpri_dma_endp_dir dir) {
	int res = 0, gsi_id, endp_id;
	const struct dma_gsi_ep_config* ep;
	u32 max_gsi;

	max_gsi = (ecpri_dma_ctx->ecpri_hw_ver >= ECPRI_HW_V2_0) ?
                ECPRI_DMA_NUM_OF_GSI_HW_VER_2_0 : ECPRI_DMA_NUM_OF_GSI_HW_VER_1_0;

        if (ecpri_dma_ctx->num_of_gsi > max_gsi) {
                DMAERR("Invalid num_of_gsi:%u max:%u\n",
                        ecpri_dma_ctx->num_of_gsi, max_gsi);
                return -EINVAL;
        }


	for (gsi_id = 0; gsi_id < ecpri_dma_ctx->num_of_gsi; gsi_id++) {
		for (endp_id = 0; endp_id < ECPRI_DMA_ENDP_NUM_MAX; endp_id++) {
			
			ep = &(*ecpri_dma_ctx->endp_map)[gsi_id][endp_id];
			if (ep->valid && ep->ee == ECPRI_DMA_EE_Q6 && ep->dir == dir)
			{
				res = ecpri_dma_gsi_halt_channel(endp_id, gsi_id);
				if (res)
				{
					DMAERR("Generic EE HALT fail for ENDP:%d GSI:%d res:%d \n",
						endp_id, gsi_id, res);
				}
			}
		}
	}

	return 0;
}

int ecpri_dma_start_endp(struct ecpri_dma_endp_context *endp_cfg)
{
	int ret = 0;

	if (!endp_cfg->valid) {
		DMAERR("ENDP %d for GSI ID %d isn't valid and cannot be started\n",
			endp_cfg->endp_id, endp_cfg->gsi_id);
		return -EINVAL;
	}

	DMADBG("Starting ENDP %d for GSI ID %d\n",
				endp_cfg->endp_id, endp_cfg->gsi_id);

	ret = ecpri_dma_gsi_start_channel(endp_cfg);
	if (ret) {
		DMAERR("Start ENDP %d for GSI ID %d failed with code %d\n",
			endp_cfg->endp_id, endp_cfg->gsi_id, ret);
		return ret;
	}

	ecpri_dma_qmi_service_send_ch_cmd_q6(
		endp_cfg,
		QMI_ECPRI_CH_CMD_TYPE_START_V01,
		ECPRI_DMA_QMI_MSG_ASYNC,
		false);

	return ret;
}

int ecpri_dma_dealloc_endp(struct ecpri_dma_endp_context *endp_cfg)
{
	int ret = 0;
	struct list_head* pos = NULL, *n = NULL;
	struct ecpri_dma_outstanding_pkt_wrapper* curr_pkt_wrapper = NULL;

	if (!endp_cfg->valid) {
		DMADBG("ENDP %d isn't valid and cannot be deallocated\n", endp_cfg->endp_id);
		return -EINVAL;
	}

	ret = ecpri_dma_gsi_release_channel(endp_cfg);
	if (ret) {
		DMADBG("Release ENDP %d failed with code %d\n", endp_cfg->endp_id, ret);
		return ret;
	}

	/* Free allocated entry */
	list_for_each_safe(pos, n, &endp_cfg->outstanding_pkt_list)
	{
		curr_pkt_wrapper = list_entry(pos,
			struct ecpri_dma_outstanding_pkt_wrapper,
			link);
			list_del(&curr_pkt_wrapper->link);
			kmem_cache_free(endp_cfg->available_outstanding_pkts_cache,
				curr_pkt_wrapper);
	}

	pos = NULL;
	n = NULL;
	list_for_each_safe(pos, n, &endp_cfg->completed_pkt_list)
	{
		curr_pkt_wrapper = list_entry(pos,
			struct ecpri_dma_outstanding_pkt_wrapper,
			link);
		list_del(&curr_pkt_wrapper->link);
		kmem_cache_free(endp_cfg->available_outstanding_pkts_cache,
			curr_pkt_wrapper);
	}

	pos = NULL;
	n = NULL;
	list_for_each_safe(pos, n, &endp_cfg->available_outstanding_pkts_list)
	{
		curr_pkt_wrapper = list_entry(pos,
			struct ecpri_dma_outstanding_pkt_wrapper,
			link);
		list_del(&curr_pkt_wrapper->link);
		kmem_cache_free(endp_cfg->available_outstanding_pkts_cache,
			curr_pkt_wrapper);
	}

	kmem_cache_destroy(endp_cfg->available_outstanding_pkts_cache);
	endp_cfg->curr_outstanding_num = 0;
	endp_cfg->curr_completed_num = 0;

	return ret;
}

/**
 * ecpri_dma_post_init() - Initialize the DMA Driver (Part II).
 * This part contains all initialization which requires interaction with
 * DMA & GSI HW.
 *
 * Initialize DMA HAL
 */
static int ecpri_dma_post_init(void)
{
	bool ready = false;
	int result = 0, ee = 0, gsi_id = 0;
	struct gsi_per_props gsi_props;

	DMADBG("post_init start\n");

	if (ecpri_dma_ctx == NULL) {
		DMADBG("eCPRI DMA driver wasn't initialized\n");
		return -ENXIO;
	}

	/* Prevent consequent calls from trying to load the FW again. */
	mutex_lock(&ecpri_dma_ctx->lock);
	ready = ecpri_dma_is_ready();
	mutex_unlock(&ecpri_dma_ctx->lock);
	if (ready)
		return 0;

	if (ecpri_dma_hal_init(ecpri_dma_ctx->ecpri_hw_ver, ecpri_dma_ctx->mmio,
		ecpri_dma_ctx->ecpri_dma_cfg_offset, ecpri_dma_ctx->pdev)) {
		DMAERR("fail to init ecpri_dma_hal\n");
		result = -EFAULT;
		goto fail_dmahal;
	}

	/* Configure DMA HW */
	result = ecpri_dma_hw_init();
	if (result) {
		DMAERR("Error initializing eCPRI DMA HW\n");
		result = -ENODEV;
		goto fail_init_hw;
	}
	DMADBG("eCPRI DMA HW initialization sequence completed");

	/* Register DMA IRQ handler*/
	result = ecpri_dma_interrupts_init(ecpri_dma_ctx->ecpri_dma_irq,
		ecpri_dma_ctx->ee, &ecpri_dma_ctx->master_pdev->dev);
	if (result) {
		DMAERR("eCPRI DMA initialization of interrupts failed\n");
		result = -ENODEV;
		goto fail_init_interrupts;
	}

	memset(&gsi_props, 0, sizeof(gsi_props));
	gsi_props.ver = ecpri_dma_ctx->gsi_ver;
	gsi_props.ee = ecpri_dma_ctx->ee;
	gsi_props.num_of_gsi = ecpri_dma_ctx->num_of_gsi;
	gsi_props.intr = GSI_INTR_IRQ;
	gsi_props.phys_addr = ecpri_dma_ctx->gsi_mem_base;
	gsi_props.size = ecpri_dma_ctx->gsi_mem_size;
	for (gsi_id = 0; gsi_id < ecpri_dma_ctx->num_of_gsi; gsi_id++) {
		for (ee = 0; ee < ECPRI_DMA_NUM_EE; ee++)
		{
			if (ee == ECPRI_DMA_EE_Q6)
				gsi_props.irq[gsi_id][ee] = -1;
			else
				gsi_props.irq[gsi_id][ee] = ecpri_dma_ctx->gsi_irq[gsi_id][ee];

			/*	AP EE, Q6 EE and PF EE in GSI 1 doesn't have HW CHs, for other
					EEs there are HW CHs */
			if (ee == ECPRI_DMA_EE_AP || ee == ECPRI_DMA_EE_Q6 ||
				(ee == ECPRI_DMA_EE_PF && gsi_id == ECPRI_DMA_MHI_PF_GSI_ID)) {
				gsi_props.mhi_er_id_limits_valid[gsi_id][ee] = false;
			} else{
				gsi_props.mhi_er_id_limits_valid[gsi_id][ee] = true;
			}
		}
	}
	gsi_props.mhi_er_id_limits[0] = 0;
	gsi_props.mhi_er_id_limits[1] = ECPRI_DMA_MHI_MAX_HW_CHANNELS - 1;
	gsi_props.notify_cb = ecpri_dma_gsi_notify_cb;
	gsi_props.req_clk_cb = NULL;
	gsi_props.rel_clk_cb = NULL;
	gsi_props.clk_status_cb = ecpri_dma_active_clks_status;
	gsi_props.enable_clk_bug_on = ecpri_dma_handle_gsi_differ_irq;

	result = gsi_register_device(&gsi_props,
		&ecpri_dma_ctx->gsi_dev_hdl);
	if (result != GSI_STATUS_SUCCESS) {
		DMAERR(":gsi register error - %d\n", result);
		result = -ENODEV;
		goto fail_init_interrupts;
	}
	DMADBG("DMA gsi is registered\n");

	/* Set ENDP mappings according to HW version and flavor */
	result = ecpri_dma_get_endp_mapping(ecpri_dma_ctx->ecpri_hw_ver,
		ecpri_dma_ctx->hw_flavor, &(ecpri_dma_ctx->endp_map));
	if (result) {
		DMAERR("Failed retrieving eCPRI DMA ENDP mapping\n");
		result = -ENODEV;
		goto fail_endp_map;
	}

	result = ecpri_dma_setup_dma_endps(ecpri_dma_ctx->endp_map);
	if (result) {
		DMAERR("Failed setup of eCPRI DMA ENDPs\n");
		result = -ENODEV;
		goto fail_endp_map;
	}
	result = ecpri_dma_enable_dma_endps(ecpri_dma_ctx->endp_map);
	if (result) {
		DMAERR("Failed enabling eCPRI DMA ENDPs\n");
		result = -ENODEV;
		goto fail_endp_map;
	}

	/* Init panic handler */
	ecpri_dma_register_panic_hdlr();

#if defined(CONFIG_DEBUG_FS) && !defined(ECPRI_NO_PRINTS)
	ecpri_dma_debugfs_init();
#endif

#ifdef CONFIG_ECPRI_DMA_UT
	result = ecpri_dma_ut_module_init();
	if (result) {
		DMAERR("Failed UT module init\n");
		result = -ENODEV;
		goto fail_remove_debugfs;
	}
#endif

	result = ecpri_dma_alloc_exception_endp();
	if (result) {
		DMAERR("Failed allocating and starting exception ENDPs\n");
		result = -ENODEV;
		goto fail_endp_map;
	}

	DMADBG("eCPRI DMA post init completed");

	return 0;
#ifdef CONFIG_ECPRI_DMA_UT
fail_remove_debugfs:
	ecpri_dma_debugfs_remove();
#endif
fail_endp_map:
	gsi_deregister_device(ecpri_dma_ctx->gsi_dev_hdl, false);
fail_init_interrupts:
	ecpri_dma_interrupts_destroy(ecpri_dma_ctx->ecpri_dma_irq,
				     &ecpri_dma_ctx->master_pdev->dev);
fail_init_hw:
	ecpri_dma_hal_destroy();
fail_dmahal:
	return result;
}

static int ecpri_dma_get_dts_configuration(struct platform_device* pdev,
	struct ecpri_dma_plat_drv_res* dma_drv_res)
{
	int result = 0;
	struct resource* resource;
	int i = 0;

	dma_drv_res->ecpri_hw_ver = ECPRI_HW_NONE;
	dma_drv_res->hw_flavor = ECPRI_HW_FLAVOR_NONE;
	dma_drv_res->max_num_smmu_cb = ECPRI_DMA_SMMU_CB_MAX;
	dma_drv_res->use_uefi_boot = false;
	dma_drv_res->testing_mode = false;

	/* Get eCPRI HW Version */
	result = of_property_read_u32(pdev->dev.of_node, "qcom,ecpri-hw-ver",
		&dma_drv_res->ecpri_hw_ver);
	if ((result) || (dma_drv_res->ecpri_hw_ver == ECPRI_HW_NONE)) {
		DMAERR(":get resource failed for ecpri-hw-ver\n");
		return -ENODEV;
	}
	DMADBG(":ecpri_hw_ver = %d", dma_drv_res->ecpri_hw_ver);

	if (dma_drv_res->ecpri_hw_ver >= ECPRI_HW_MAX) {
		pr_err(":ECPRI version is greater than the MAX\n");
		return -ENODEV;
	}

	/* Get DMA HW Flavor */
	result = of_property_read_u32(pdev->dev.of_node, "qcom,ecpri-hw-flavor",
		&dma_drv_res->hw_flavor);
	if ((result) || (dma_drv_res->hw_flavor == ECPRI_HW_FLAVOR_NONE)) {
		DMAERR(":get resource failed for ecpri-hw-flavor\n");
		return -ENODEV;
	}
	DMADBG(":hw_flavor = %d", dma_drv_res->hw_flavor);

	/* Get DMA wrapper address */
	result = of_property_read_u32(pdev->dev.of_node, "qcom,ecpri-dma-cfg-offset",
		&dma_drv_res->ecpri_dma_cfg_offset);
	if (!result) {
		DMADBG(":Read offset of DMA_CFG from DMA_WRAPPER_BASE = 0x%x\n",
			dma_drv_res->ecpri_dma_cfg_offset);
	}
	else {
		dma_drv_res->ecpri_dma_cfg_offset = 0;
		DMADBG(":DMA_CFG_OFFSET not defined. Using default one\n");
	}

	resource = platform_get_resource_byname(pdev, IORESOURCE_MEM,
		"ecpri-dma-base");
	if (!resource) {
		DMAERR(":get resource failed for ecpri-dma-base!\n");
		return -ENODEV;
	}
	dma_drv_res->ecpri_dma_mem_base = resource->start;
	dma_drv_res->ecpri_dma_mem_size = resource_size(resource);
	DMADBG(":ecpri-dma-base = 0x%x, size = 0x%x\n",
		dma_drv_res->ecpri_dma_mem_base,
		dma_drv_res->ecpri_dma_mem_size);

	smmu_info.ecpri_dma_base = dma_drv_res->ecpri_dma_mem_base;
	smmu_info.ecpri_dma_size = dma_drv_res->ecpri_dma_mem_size;

	/* Get DMA GSI address */
	resource = platform_get_resource_byname(pdev, IORESOURCE_MEM,
		"gsi-base");
	if (!resource) {
		DMAERR(":get resource failed for gsi-base\n");
		return -ENODEV;
	}
	dma_drv_res->gsi_mem_base = resource->start;
	dma_drv_res->gsi_mem_size = resource_size(resource);
	DMADBG(":gsi-base = 0x%x, size = 0x%x\n",
		dma_drv_res->gsi_mem_base,
		dma_drv_res->gsi_mem_size);

	/* Get DMA GSI 0 IRQ numbers */
	resource = platform_get_resource_byname(pdev, IORESOURCE_IRQ,
		"gsi-irq-ap");
	if (!resource) {
		DMAERR(":get resource failed for gsi-irq-ap\n");
		return -ENODEV;
	}
	dma_drv_res->gsi_irq[0][ECPRI_DMA_EE_AP] = resource->start;
	DMADBG(":gsi-irq-ap = %d\n", dma_drv_res->gsi_irq[0][ECPRI_DMA_EE_AP]);

	resource = platform_get_resource_byname(pdev, IORESOURCE_IRQ,
		"gsi-irq-vm0");
	if (!resource) {
		DMAERR(":get resource failed for gsi-irq-vm0\n");
		return -ENODEV;
	}
	dma_drv_res->gsi_irq[0][ECPRI_DMA_EE_VM0] = resource->start;
	DMADBG(":gsi-irq-vm0 = %d\n", dma_drv_res->gsi_irq[0][ECPRI_DMA_EE_VM0]);

	resource = platform_get_resource_byname(pdev, IORESOURCE_IRQ,
		"gsi-irq-vm1");
	if (!resource) {
		DMAERR(":get resource failed for gsi-irq-vm1\n");
		return -ENODEV;
	}
	dma_drv_res->gsi_irq[0][ECPRI_DMA_EE_VM1] = resource->start;
	DMADBG(":gsi-irq-vm1 = %d\n", dma_drv_res->gsi_irq[0][ECPRI_DMA_EE_VM1]);

	resource = platform_get_resource_byname(pdev, IORESOURCE_IRQ,
		"gsi-irq-vm2");
	if (!resource) {
		DMAERR(":get resource failed for gsi-irq-vm2\n");
		return -ENODEV;
	}
	dma_drv_res->gsi_irq[0][ECPRI_DMA_EE_VM2] = resource->start;
	DMADBG(":gsi-irq-vm2 = %d\n", dma_drv_res->gsi_irq[0][ECPRI_DMA_EE_VM2]);

	resource = platform_get_resource_byname(pdev, IORESOURCE_IRQ,
		"gsi-irq-vm3");
	if (!resource) {
		DMAERR(":get resource failed for gsi-irq-vm3\n");
		return -ENODEV;
	}
	dma_drv_res->gsi_irq[0][ECPRI_DMA_EE_VM3] = resource->start;
	DMADBG(":gsi-irq-vm3 = %d\n", dma_drv_res->gsi_irq[0][ECPRI_DMA_EE_VM3]);

	resource = platform_get_resource_byname(pdev, IORESOURCE_IRQ,
		"gsi-0-irq-ee6");
	if (!resource) {
		DMAERR(":get resource failed for gsi-0-irq-ee6\n");
		return -ENODEV;
	}
	dma_drv_res->gsi_irq[0][6] = resource->start;
	DMADBG(":gsi-0-irq-ee6 = %d\n", dma_drv_res->gsi_irq[0][6]);

	if (dma_drv_res->ecpri_hw_ver > ECPRI_HW_V1_0)
	{
		/* Get DMA GSI 1 IRQ numbers */
		resource = platform_get_resource_byname(pdev, IORESOURCE_IRQ,
			"gsi-1-irq-ap");
		if (!resource) {
			DMAERR(":get resource failed for gsi-1-irq-ap\n");
			return -ENODEV;
		}
		dma_drv_res->gsi_irq[1][ECPRI_DMA_EE_AP] = resource->start;
		DMADBG(":gsi-1-irq-ap = %d\n", dma_drv_res->gsi_irq[1][ECPRI_DMA_EE_AP]);

		resource = platform_get_resource_byname(pdev, IORESOURCE_IRQ,
			"gsi-1-irq-ee-2");
		if (!resource) {
			DMAERR(":get resource failed for gsi-1-irq-ee-2\n");
			return -ENODEV;
		}
		dma_drv_res->gsi_irq[1][2] = resource->start;
		DMADBG(":gsi-1-irq-ee-2 = %d\n", dma_drv_res->gsi_irq[1][2]);

		resource = platform_get_resource_byname(pdev, IORESOURCE_IRQ,
			"gsi-1-irq-ee-3");
		if (!resource) {
			DMAERR(":get resource failed for gsi-1-irq-ee-3\n");
			return -ENODEV;
		}
		dma_drv_res->gsi_irq[1][3] = resource->start;
		DMADBG(":gsi-1-irq-ee-3 = %d\n", dma_drv_res->gsi_irq[1][3]);

		resource = platform_get_resource_byname(pdev, IORESOURCE_IRQ,
			"gsi-1-irq-ee-4");
		if (!resource) {
			DMAERR(":get resource failed for gsi-1-irq-ee-4\n");
			return -ENODEV;
		}
		dma_drv_res->gsi_irq[1][4] = resource->start;
		DMADBG(":gsi-1-irq-ee4 = %d\n", dma_drv_res->gsi_irq[1][4]);

		resource = platform_get_resource_byname(pdev, IORESOURCE_IRQ,
			"gsi-1-irq-ee-5");
		if (!resource) {
			DMAERR(":get resource failed for gsi-2-irq-ee2\n");
			return -ENODEV;
		}
		dma_drv_res->gsi_irq[1][5] = resource->start;
		DMADBG(":gsi-1-irq-ee-5 = %d\n", dma_drv_res->gsi_irq[1][5]);

		resource = platform_get_resource_byname(pdev, IORESOURCE_IRQ,
			"gsi-1-irq-ee-6");
		if (!resource) {
			DMAERR(":get resource failed for gsi-1-irq-ee6\n");
			return -ENODEV;
		}
		dma_drv_res->gsi_irq[1][6] = resource->start;
		DMADBG(":gsi-1-irq-ee-6 = %d\n", dma_drv_res->gsi_irq[1][6]);

		/* Get DMA GSI 2 IRQ numbers */
		resource = platform_get_resource_byname(pdev, IORESOURCE_IRQ,
			"gsi-2-irq-ap");
		if (!resource) {
			DMAERR(":get resource failed for gsi-2-irq-ap\n");
			return -ENODEV;
		}
		dma_drv_res->gsi_irq[2][ECPRI_DMA_EE_AP] = resource->start;
		DMADBG(":gsi-2-irq-ap = %d\n", dma_drv_res->gsi_irq[2][ECPRI_DMA_EE_AP]);

		resource = platform_get_resource_byname(pdev, IORESOURCE_IRQ,
			"gsi-2-irq-ee-2");
		if (!resource) {
			DMAERR(":get resource failed for gsi-2-irq-ee2\n");
			return -ENODEV;
		}
		dma_drv_res->gsi_irq[2][2] = resource->start;
		DMADBG(":gsi-2-irq-ee-2 = %d\n", dma_drv_res->gsi_irq[2][2]);

		resource = platform_get_resource_byname(pdev, IORESOURCE_IRQ,
			"gsi-2-irq-ee-3");
		if (!resource) {
			DMAERR(":get resource failed for gsi-2-irq-ee-3\n");
			return -ENODEV;
		}
		dma_drv_res->gsi_irq[2][3] = resource->start;
		DMADBG(":gsi-2-irq-ee-3 = %d\n", dma_drv_res->gsi_irq[2][3]);

		resource = platform_get_resource_byname(pdev, IORESOURCE_IRQ,
			"gsi-2-irq-ee-4");
		if (!resource) {
			DMAERR(":get resource failed for gsi-2-irq-ee-4\n");
			return -ENODEV;
		}
		dma_drv_res->gsi_irq[2][4] = resource->start;
		DMADBG(":gsi-2-irq-ee-4 = %d\n", dma_drv_res->gsi_irq[2][4]);

		resource = platform_get_resource_byname(pdev, IORESOURCE_IRQ,
			"gsi-2-irq-ee-5");
		if (!resource) {
			DMAERR(":get resource failed for gsi-2-irq-ee4\n");
			return -ENODEV;
		}
		dma_drv_res->gsi_irq[2][5] = resource->start;
		DMADBG(":gsi-2-irq-ee-5 = %d\n", dma_drv_res->gsi_irq[2][5]);

		resource = platform_get_resource_byname(pdev, IORESOURCE_IRQ,
			"gsi-2-irq-ee-6");
		if (!resource) {
			DMAERR(":get resource failed for gsi-2-irq-ee6\n");
			return -ENODEV;
		}
		dma_drv_res->gsi_irq[2][6] = resource->start;
		DMADBG(":gsi-2-irq-ee-6 = %d\n", dma_drv_res->gsi_irq[2][6]);
	}

	/* Get DMA IRQ number */
	resource = platform_get_resource_byname(pdev, IORESOURCE_IRQ,
		"ecpri-dma-irq");
	if (!resource) {
		DMAERR(":get resource failed for dma-irq\n");
		return -ENODEV;
	}
	dma_drv_res->ecpri_dma_irq = resource->start;
	DMADBG(":ecpri-dma-irq = %d\n", dma_drv_res->ecpri_dma_irq);

	/* Get EE number */
	result = of_property_read_u32(pdev->dev.of_node, "qcom,ee",
		&dma_drv_res->ee);
	if (result)
		dma_drv_res->ee = 0;
	DMADBG(":ee = %u\n", dma_drv_res->ee);

	/* Get using UEFI boot */
	dma_drv_res->use_uefi_boot =
		of_property_read_bool(pdev->dev.of_node,
			"qcom,use-uefi-boot");
	DMADBG(":Is UEFI loading used ? (%s)\n",
		dma_drv_res->use_uefi_boot
		? "Yes" : "No");

	/* Get test mode */
	dma_drv_res->testing_mode =
		of_property_read_bool(pdev->dev.of_node,
			"qcom,testing-mode");
	DMADBG(":Is in testing mode ? (%s)\n",
		dma_drv_res->testing_mode
		? "Yes" : "No");

	/* Get max number of SMMU context banks number */
	result = of_property_read_u32(pdev->dev.of_node,
		"qcom,max_num_smmu_cb",
		&dma_drv_res->max_num_smmu_cb);
	if (result)
		DMADBG(":using default max number of cb = %d\n",
			dma_drv_res->max_num_smmu_cb);
	else
		DMADBG(":found dma_drv_res->max_num_smmu_cb = %d\n",
			dma_drv_res->max_num_smmu_cb);

	/* Get SMMU configs*/
		/* Init SMMUs in bypass mode */
	for (i = 0; i < ECPRI_DMA_SMMU_CB_MAX; i++)
		ecpri_dma_ctx->s1_bypass_arr[i] = true;

	return 0;
}

static enum gsi_ver ecpri_dma_get_gsi_ver(enum ecpri_hw_ver hw_ver)
{
	enum gsi_ver gsi_ver;

	switch (hw_ver) {
	case ECPRI_HW_V1_0:
	case ECPRI_HW_V2_0:
		gsi_ver = GSI_VER_3_0;
		break;
	default:
		DMAERR("No GSI version for ecpri_dma type %d\n", hw_ver);
		WARN_ON(1);
		gsi_ver = GSI_VER_ERR;
	}

	DMADBG("GSI version %d\n", gsi_ver);

	return gsi_ver;
}

/**
 * ecpri_dma_pre_init() - Initialize the eCPRI DMA Driver.
 * This part contains all initialization which doesn't require DMA HW, such
 * as structure allocations and initializations, register writes, etc.
 *
 * @resource_p:	contain platform specific values from DTS file
 * @pdev:	The platform device structure representing the DMA driver
 *
 * Function initialization process:
 * Allocate memory for the driver context data struct
 * Initializing the ecpri_dma_ctx with :
 *    1)parsed values from the dts file
 *    2)parameters passed to the module initialization
 *    3)read HW values(such as core memory size)
 *    4)Initialize IPC logs
 * Map GSI core registers to CPU memory
 * Map DMA core registers to CPU memory
 * Vote for clocks
 * Initialize DMA Ready CB list
 */
static int ecpri_dma_pre_init(const struct ecpri_dma_plat_drv_res *resource_p,
	struct platform_device *dma_pdev)
{
	int result = 0;
	int ee = 0, gsi_id = 0;
	void* ssr_hdl;

	pr_info("DMA Driver initialization started\n");
	if (!ecpri_dma_ctx) {
		result = -ENOMEM;
		goto fail_mem_ctx;
	}
	memset(ecpri_dma_ctx->endp_ctx, 0, sizeof(ecpri_dma_ctx->endp_ctx));

	/* Init IPC logs */
	ecpri_dma_ctx->logbuf = ipc_log_context_create(ECPRI_DMA_IPC_LOG_PAGES,
		"ecpri_dma", 0);
	if (ecpri_dma_ctx->logbuf == NULL)
		DMADBG("failed to create IPC log, continue...\n");

	ecpri_dma_ctx->logbuf_low = ipc_log_context_create(ECPRI_DMA_IPC_LOG_PAGES,
		"ecpri_dma_low", 0);
	if (ecpri_dma_ctx->logbuf_low == NULL)
		DMADBG("failed to create IPC log, continue...\n");

	/* Set master pdev and pdev*/
	ecpri_dma_ctx->master_pdev = dma_pdev;
	ecpri_dma_ctx->pdev = &dma_pdev->dev;

	/* Init driver configurations according to DTSi values*/
	ecpri_dma_ctx->ecpri_hw_ver = resource_p->ecpri_hw_ver;
	ecpri_dma_ctx->hw_flavor = resource_p->hw_flavor;
	ecpri_dma_ctx->ecpri_dma_mem_base = resource_p->ecpri_dma_mem_base;
	ecpri_dma_ctx->ecpri_dma_mem_size = resource_p->ecpri_dma_mem_size;
	ecpri_dma_ctx->gsi_mem_base = resource_p->gsi_mem_base;
	ecpri_dma_ctx->gsi_mem_size = resource_p->gsi_mem_size;
	ecpri_dma_ctx->ecpri_dma_irq = resource_p->ecpri_dma_irq;

	if (ecpri_dma_ctx->ecpri_hw_ver >= ECPRI_HW_V2_0)
		ecpri_dma_ctx->num_of_gsi = ECPRI_DMA_NUM_OF_GSI_HW_VER_2_0;
	else
		ecpri_dma_ctx->num_of_gsi = ECPRI_DMA_NUM_OF_GSI_HW_VER_1_0;

	for (gsi_id = 0; gsi_id < ecpri_dma_ctx->num_of_gsi; gsi_id++)
		for (ee = 0; ee < ECPRI_DMA_NUM_EE; ee++)
			ecpri_dma_ctx->gsi_irq[gsi_id][ee] =
				resource_p->gsi_irq[gsi_id][ee];

	ecpri_dma_ctx->ee = resource_p->ee;
	ecpri_dma_ctx->max_num_smmu_cb = resource_p->max_num_smmu_cb;
	ecpri_dma_ctx->ecpri_dma_cfg_offset = resource_p->ecpri_dma_cfg_offset;
	ecpri_dma_ctx->use_uefi_boot = resource_p->use_uefi_boot;
	ecpri_dma_ctx->testing_mode = resource_p->testing_mode;
	ecpri_dma_ctx->ecpri_dma_num_endps = ECPRI_DMA_ENDP_NUM_MAX;

	/* setup DMA register access */
	DMADBG("Mapping 0x%x\n", resource_p->ecpri_dma_mem_base +
		ecpri_dma_ctx->ecpri_dma_cfg_offset);
	ecpri_dma_ctx->mmio = ioremap(resource_p->ecpri_dma_mem_base +
		ecpri_dma_ctx->ecpri_dma_cfg_offset,
		resource_p->ecpri_dma_mem_size);
	if (!ecpri_dma_ctx->mmio) {
		DMAERR(":ecpri_dma-base ioremap err\n");
		result = -EFAULT;
		goto fail_remap;
	}
	DMADBG(
		"base(0x%x)+offset(0x%x)=(0x%x) mapped to (%px) with len (0x%x)\n",
		resource_p->ecpri_dma_mem_base,
		ecpri_dma_ctx->ecpri_dma_cfg_offset,
		resource_p->ecpri_dma_mem_base + ecpri_dma_ctx->ecpri_dma_cfg_offset,
		ecpri_dma_ctx->mmio,
		resource_p->ecpri_dma_mem_size);

	/* Get GSI version */
	ecpri_dma_ctx->gsi_ver =
		ecpri_dma_get_gsi_ver(ecpri_dma_ctx->ecpri_hw_ver);

	/* setup GSI register access */
	if (gsi_map_base(ecpri_dma_ctx->gsi_mem_base, ecpri_dma_ctx->gsi_mem_size,
		ecpri_dma_ctx->gsi_ver, ecpri_dma_ctx->num_of_gsi) != 0) {
		DMAERR("Allocation of gsi base failed\n");
		result = -EFAULT;
		goto fail_remap;
	}

	/* Init exception replenish WQ*/
	ecpri_dma_ctx->exception_ctx.ecpri_dma_exception_wq =
		create_singlethread_workqueue(
		"exception_ctx.ecpri_dma_exception_wq");
	if (!ecpri_dma_ctx->exception_ctx.ecpri_dma_exception_wq) {
		DMAERR("workqueue creation failed\n");
		return -ENOMEM;
	}

	result = ecpri_dma_qmi_service_init();
	if (0 != result)
	{
		DMAERR("QMI init failed\n");
		ecpri_dma_assert();
	}

	/* Register for Local Modem SSR */
#if IS_ENABLED(CONFIG_QCOM_Q6V5_PAS)
	ssr_hdl = qcom_register_ssr_notifier(SUBSYS_LOCAL_MODEM,
		&ecpri_dma_lcl_mdm_ssr_notifier);
#else
	ssr_hdl = subsys_notif_register_notifier(SUBSYS_LOCAL_MODEM,
		&ecpri_dma_lcl_mdm_ssr_notifier);
#endif

	if (!IS_ERR(ssr_hdl))
		ecpri_dma_ctx->ssr_ctx.lcl_mdm_subsys_notify_handle = ssr_hdl;
	else {
		result = PTR_ERR(ssr_hdl);
		DMAERR("local modem ssr register fail result=%d\n", result);
		goto fail_remap;
	}

	DMADBG("pre_init complete\n");

	return 0;

fail_remap:
	if(ecpri_dma_ctx->logbuf)
		ipc_log_context_destroy(ecpri_dma_ctx->logbuf);
	if (ecpri_dma_ctx->logbuf_low)
		ipc_log_context_destroy(ecpri_dma_ctx->logbuf_low);
fail_mem_ctx:
	return result;
}

int ecpri_dma_smmu_plat_drv_probe(struct platform_device *pdev_p)
{
	int result;

	DMADBG("ecpri_dma_smmu_plat_drv_probe() - start\n");

	/* Verify context is initialized */
	if (ecpri_dma_ctx == NULL) {
		DMAERR("ecpri_dma_ctx was not initialized\n");
		return -EPROBE_DEFER;
	}

	/* Probe eCPRI DMA device */
	if (of_device_is_compatible(pdev_p->dev.of_node,
	 "qcom,ecpri-dma-smmus")) {
		DMAERR("Probing: qcom,ecpri-dma-smmus\n");

		result = of_platform_populate(pdev_p->dev.of_node,
			ecpri_dma_plat_drv_match, NULL, &pdev_p->dev);

		if (result) {
			DMAERR("failed to populate platform\n");
			return result;
		}

		return 0;

	} else if (of_device_is_compatible(pdev_p->dev.of_node,
	 "qcom,ecpri-dma-smmu-gen-cb")) {
		DMAERR("Probing: qcom,ecpri-dma-smmu-gen-cb\n");
		result = ecpri_dma_smmu_cb_probe(&pdev_p->dev,
			ECPRI_DMA_SMMU_CB_GEN);
			result = 0;
			if (result) {
				DMAERR("Gen CB probing failed\n");
				return result;
			}

		return 0;

	} else if (of_device_is_compatible(pdev_p->dev.of_node,
	 "qcom,ecpri-dma-smmu-eth-cb")) {
		DMAERR("Probing: qcom,ecpri-dma-smmu-eth-cb\n");
		result = ecpri_dma_smmu_cb_probe(&pdev_p->dev,
			ECPRI_DMA_SMMU_CB_ETH);
		result = 0;
		if (result) {
			DMAERR("Eth CB probing failed\n");
			return result;
		}

		return 0;

	} else if (of_device_is_compatible(pdev_p->dev.of_node,
	 "qcom,ecpri-dma-smmu-mhi-cb")) {
		DMAERR("Probing: qcom,ecpri-dma-smmu-mhi-cb\n");
			result = ecpri_dma_smmu_cb_probe(&pdev_p->dev,
			ECPRI_DMA_SMMU_CB_MHI);
		result = 0;
		if (result) {
			DMAERR("MHI CB probing failed\n");
			return result;
		}

		return 0;
	}

	DMADBG("ALL CBs probed\n");
	/* Assign CB pointer to the context */

	return 0;
}

int ecpri_dma_plat_drv_probe(struct platform_device *pdev_p)
{
	int result;

	DMADBG("ecpri_dma_plat_drv_probe() - start\n");

	/* Verify context is initialized */
	if (ecpri_dma_ctx == NULL) {
		DMAERR("ecpri_dma_ctx was not initialized\n");
		return -EPROBE_DEFER;
	}

	/* Probe eCPRI DMA device */
	DMAERR("Probing: qcom,ecpri-dma\n");


	if (ecpri_dma_ctx->num_smmu_cb_probed < 3)
	{
		DMAERR("Probing: waiting for all SMMU CBs\n");
		return -EPROBE_DEFER;
	}

	result = ecpri_dma_get_dts_configuration(pdev_p, &ecpri_dma_res);
	if (result) {
		DMAERR("DMA device probing failed\n");
		return result;
	}

	ecpri_dma_ctx->master_pdev = pdev_p;
	ecpri_dma_ctx->pdev = &pdev_p->dev;

	result = of_platform_populate(pdev_p->dev.of_node,
		ecpri_dma_plat_drv_match, NULL, &pdev_p->dev);

	if (result) {
		DMAERR("failed to populate platform\n");
		return result;
	}

	/* Proceed with initialization */
	result = ecpri_dma_pre_init(&ecpri_dma_res,
		ecpri_dma_ctx->master_pdev);
	if (result) {
		DMAERR("ecpri_dma_pre_init failed\n");
		return result;
	}

	result = ecpri_dma_post_init();
	if (result) {
		DMAERR("DMA post init failed %d\n", result);
		return result;
	}

	if (result && result != -EPROBE_DEFER)
		DMAERR("ecpri_dma: ecpri_dma_plat_drv_probe failed\n");

	return result;
}

int ecpri_dma_register_ready_cb(void (*ecpri_dma_ready_cb)(void *user_data),
	void *user_data)
{
	struct ecpri_dma_ready_cb_wrapper *cb_wrapper;

	if (!ecpri_dma_ctx) {
		DMADBG("Can't register ready CB yet\n");
		return -EPERM;
	}

	mutex_lock(&ecpri_dma_ctx->lock);
	if (ecpri_dma_is_ready()) {
		DMADBG("eCPRI DMA driver finished initialization already\n");
		mutex_unlock(&ecpri_dma_ctx->lock);
		return -EEXIST;
	}

	cb_wrapper =
		kmalloc(sizeof(struct ecpri_dma_ready_cb_wrapper), GFP_KERNEL);
	if (!cb_wrapper) {
		mutex_unlock(&ecpri_dma_ctx->lock);
		return -ENOMEM;
	}

	cb_wrapper->info.notify = ecpri_dma_ready_cb;
	cb_wrapper->info.userdata = user_data;

	list_add_tail(&cb_wrapper->link, &ecpri_dma_ctx->ecpri_dma_ready_cb_list);
	mutex_unlock(&ecpri_dma_ctx->lock);

	return 0;
}

static int __init ecpri_dma_module_init(void)
{
	int ret;

	pr_info("eCPRI DMA module init\n");

	ecpri_dma_ctx = kzalloc(sizeof(*ecpri_dma_ctx), GFP_KERNEL);
	if (!ecpri_dma_ctx) {
		return -ENOMEM;
	}
	mutex_init(&ecpri_dma_ctx->lock);
	mutex_init(&ecpri_dma_ctx->mhi_memcpy_setup_lock);
	mutex_init(&ecpri_dma_ctx->ssr_ctx.lock);

	/* Init ready CB list */
	INIT_LIST_HEAD(&ecpri_dma_ctx->ecpri_dma_ready_cb_list);

	/* Register as a platform device driver */
	ret = platform_driver_register(&ecpri_dma_smmu_plat_drv);
	if(ret)
	{
		DMAERR("SMMU Register failed %d\n", ret);
		return ret;
	}
	
	ret = platform_driver_register(&ecpri_dma_smmu_gen_plat_drv);
	if(ret)
	{
		DMAERR("SMMU GEN Register failed %d\n", ret);
		platform_driver_unregister(&ecpri_dma_smmu_plat_drv);
		return ret;
	}
	
	ret = platform_driver_register(&ecpri_dma_smmu_eth_plat_drv);
	if(ret)
	{
		DMAERR("SMMU ETH Register failed %d\n", ret);
		platform_driver_unregister(&ecpri_dma_smmu_gen_plat_drv);
		platform_driver_unregister(&ecpri_dma_smmu_plat_drv);
		return ret;
	}
	
	ret = platform_driver_register(&ecpri_dma_smmu_mhi_plat_drv);
	if(ret)
	{
		DMAERR("SMMU MHI Register failed %d\n", ret);
		platform_driver_unregister(&ecpri_dma_smmu_eth_plat_drv);
		platform_driver_unregister(&ecpri_dma_smmu_gen_plat_drv);
		platform_driver_unregister(&ecpri_dma_smmu_plat_drv);
		return ret;
	}

	ret = platform_driver_register(&ecpri_dma_plat_drv);
	if (ret)
	{
		DMAERR("Driver Register failed %d\n", ret);

		platform_driver_unregister(&ecpri_dma_smmu_mhi_plat_drv);
		platform_driver_unregister(&ecpri_dma_smmu_eth_plat_drv);
		platform_driver_unregister(&ecpri_dma_smmu_gen_plat_drv);
		platform_driver_unregister(&ecpri_dma_smmu_plat_drv);
	}
	
	return ret;
}
subsys_initcall(ecpri_dma_module_init);

static void ecpri_dma_dealloc_exception(void)
{
	int ret = 0, i = 0;

	ret = ecpri_dma_stop_endp(
		ecpri_dma_ctx->exception_ctx.ep);
	if (ret != 0) {
		DMAERR("Unable to stop exception endpoint, ENDP ID:%d\n",
			ecpri_dma_ctx->exception_ctx.ep->endp_id);
		ecpri_dma_assert();
	}

	ret = ecpri_dma_reset_endp(
		ecpri_dma_ctx->exception_ctx.ep);
	if (ret != 0) {
		DMAERR("Unable to reset exception endpoint, ENDP ID:%d\n",
			ecpri_dma_ctx->exception_ctx.ep->endp_id);
		ecpri_dma_assert();
	}

	ret = ecpri_dma_dealloc_endp(
		ecpri_dma_ctx->exception_ctx.ep);
	if (ret != 0) {
		DMAERR("Unable to dealloc exception endpoint, ENDP ID:%d\n",
			ecpri_dma_ctx->exception_ctx.ep->endp_id);
		ecpri_dma_assert();
	}

	/* Destroy WQ */
	destroy_workqueue(
		ecpri_dma_ctx->exception_ctx.ecpri_dma_exception_wq);

	/* Free buffers */
	for (i = 0; i < ECPRI_DMA_EXCEPTION_RING_SIZE; i++) {
		dma_free_coherent(ecpri_dma_get_smmu_ctx(ECPRI_DMA_SMMU_CB_ETH)->dev,
			ECPRI_DMA_DP_EXCEPTION_BUFF_SIZE,
			ecpri_dma_ctx->exception_ctx.exception_buffs[i].virt_base,
			ecpri_dma_ctx->exception_ctx.exception_buffs[i].phys_base);
	}
}

static void __exit ecpri_dma_module_exit(void)
{
	enum ecpri_hw_flavor hw_flavor = ECPRI_DMA_GET_HW_FLAVOR();
	int endp_id = 0, gsi_id = 0;
	struct ecpri_dma_endp_context* curr_endp = NULL;
	int ret = 0;

	DMADBG("Start driver unload\n");

	if (ECPRI_HW_FLAVOR_RU != hw_flavor &&
		ECPRI_HW_FLAVOR_DU_L2 != hw_flavor) {
		DMAERR(
			"eCPRI DMA driver cannot be unloaded on PCIe flavor. flv=%d\n",
			hw_flavor);
		ecpri_dma_assert();
	}

#if IS_ENABLED(CONFIG_QCOM_Q6V5_PAS)
	qcom_unregister_ssr_notifier(
		ecpri_dma_ctx->ssr_ctx.lcl_mdm_subsys_notify_handle,
		&ecpri_dma_lcl_mdm_ssr_notifier);
#else
	subsys_notif_unregister_notifier(
		ecpri_dma_ctx->ssr_ctx.lcl_mdm_subsys_notify_handle,
		&ecpri_dma_lcl_mdm_ssr_notifier);
#endif

	/* Stop, reset and dealloc exception */
	ecpri_dma_dealloc_exception();

	/* Verify all CHs are stopped */
	for (gsi_id = 0; gsi_id < ecpri_dma_ctx->num_of_gsi; gsi_id++) {
		for (endp_id = 0; endp_id < ECPRI_DMA_ENDP_NUM_MAX; endp_id++) {
			curr_endp = &(ecpri_dma_ctx->endp_ctx[gsi_id][endp_id]);

			if (!curr_endp->valid || !curr_endp->gsi_ep_cfg ||
				curr_endp->gsi_ep_cfg->ee == ECPRI_DMA_EE_Q6)
				continue;

			if (gsi_get_chan_state(curr_endp->gsi_chan_hdl) ==
				GSI_CHAN_STATE_STARTED) {
				ret = ecpri_dma_stop_endp(curr_endp);
				if (ret != 0) {
					DMAERR("Unable to stop endpoint, ENDP ID:%d, GSI ID:%d\n",
						curr_endp->endp_id, curr_endp->gsi_id);
					ecpri_dma_assert();
				}
			}

			if (gsi_get_chan_state(curr_endp->gsi_chan_hdl) ==
				GSI_CHAN_STATE_STOPPED) {
				ret = ecpri_dma_reset_endp(curr_endp);
				if (ret != 0) {
					DMAERR("Unable to reset endpoint, ENDP ID:%d, GSI ID:%d\n",
						curr_endp->endp_id, curr_endp->gsi_id);
					ecpri_dma_assert();
				}
			}

			if (gsi_get_chan_state(curr_endp->gsi_chan_hdl) ==
				GSI_CHAN_STATE_ALLOCATED) {
				ret = ecpri_dma_dealloc_endp(curr_endp);
				if (ret != 0) {
					DMAERR("Unable to dealloc endpoint, ENDP ID:%d, GSI ID:%d\n",
						curr_endp->endp_id, curr_endp->gsi_id);
					ecpri_dma_assert();
				}
			}
		}
	}

	/* Un-register IRQs */
	ecpri_dma_interrupts_destroy(ecpri_dma_ctx->ecpri_dma_irq,
		&ecpri_dma_ctx->master_pdev->dev);

	/* Close QMI service */
	ecpri_dma_qmi_service_exit();

	ecpri_dma_unregister_panic_hdlr();

	/* Unmap MMIO */
	iounmap(ecpri_dma_ctx->mmio);
	ecpri_dma_ctx->mmio = NULL;

	DMADBG("Driver unloaded\n");

	/* Free Driver context */
	kfree(ecpri_dma_ctx);
	ecpri_dma_ctx = NULL;

	/* Unregister drivers */
	platform_driver_unregister(&ecpri_dma_smmu_mhi_plat_drv);
	platform_driver_unregister(&ecpri_dma_smmu_eth_plat_drv);
	platform_driver_unregister(&ecpri_dma_smmu_gen_plat_drv);
	platform_driver_unregister(&ecpri_dma_smmu_plat_drv);
	platform_driver_unregister(&ecpri_dma_plat_drv);
}

static const char * ecpri_dma_status_code_str[] =  {
	[ECPRI_DMA_STATUS_CODE_NORMAL] =
	__stringify(ECPRI_DMA_STATUS_CODE_NORMAL),

	[ECPRI_DMA_STATUS_CODE_PTP] =
	__stringify(ECPRI_DMA_STATUS_CODE_PTP),

	[ECPRI_DMA_STATUS_CODE_FLUSHED] =
	__stringify(ECPRI_DMA_STATUS_CODE_FLUSHED),

	[ECPRI_DMA_STATUS_CODE_P7_EXCEPTION] =
	__stringify(ECPRI_DMA_STATUS_CODE_P7_EXCEPTION),

	[ECPRI_DMA_STATUS_CODE_TIMEOUT_ERROR] =
	__stringify(ECPRI_DMA_STATUS_CODE_TIMEOUT_ERROR),

	[ECPRI_DMA_STATUS_CODE_PKT_LENGTH_ERROR] =
	__stringify(ECPRI_DMA_STATUS_CODE_PKT_LENGTH_ERROR),

	[ECPRI_DMA_STATUS_CODE_SDU_LENGTH_MISMATCH_ERROR] =
	__stringify(ECPRI_DMA_STATUS_CODE_SDU_LENGTH_MISMATCH_ERROR),

	[ECPRI_DMA_STATUS_CODE_TIMESTAMP_ERROR] =
	__stringify(ECPRI_DMA_STATUS_CODE_TIMESTAMP_ERROR),

	[ECPRI_DMA_STATUS_CODE_MSG_LENGTH_ERROR] =
	__stringify(ECPRI_DMA_STATUS_CODE_MSG_LENGTH_ERROR),

	[ECPRI_DMA_STATUS_CODE_MAC_FCS_ERROR] =
	__stringify(ECPRI_DMA_STATUS_CODE_MAC_FCS_ERROR),

	[ECPRI_DMA_STATUS_CODE_SECURITY_ERROR] =
	__stringify(ECPRI_DMA_STATUS_CODE_SECURITY_ERROR),

	[ECPRI_DMA_STATUS_CODE_IPV4_CHECKSUM_ERROR] =
	__stringify(ECPRI_DMA_STATUS_CODE_IPV4_CHECKSUM_ERROR),

	[ECPRI_DMA_STATUS_CODE_UDP_CHECKSUM_ERROR] =
	__stringify(ECPRI_DMA_STATUS_CODE_UDP_CHECKSUM_ERROR),

	[ECPRI_DMA_STATUS_CODE_QUDP_TRAPPED_PKT] =
	__stringify(ECPRI_DMA_STATUS_CODE_QUDP_TRAPPED_PKT),

	[ECPRI_DMA_STATUS_CODE_MAC_DST_MULTICAST] =
	__stringify(ECPRI_DMA_STATUS_CODE_MAC_DST_MULTICAST),

	[ECPRI_DMA_STATUS_CODE_NON_LCL_MAC_DST] =
	__stringify(ECPRI_DMA_STATUS_CODE_NON_LCL_MAC_DST),

	[ECPRI_DMA_STATUS_CODE_VLAN_FLTR_MISS] =
	__stringify(ECPRI_DMA_STATUS_CODE_VLAN_FLTR_MISS),

	[ECPRI_DMA_STATUS_CODE_IP_FLTR_MISS] =
	__stringify(ECPRI_DMA_STATUS_CODE_IP_FLTR_MISS),

	[ECPRI_DMA_STATUS_CODE_IPV4_FRAG] =
	__stringify(ECPRI_DMA_STATUS_CODE_IPV4_FRAG),

	[ECPRI_DMA_STATUS_CODE_IPV4_OPTIONS] =
	__stringify(ECPRI_DMA_STATUS_CODE_IPV4_OPTIONS),

	[ECPRI_DMA_STATUS_CODE_UNSUP_ETHER_TYPE] =
	__stringify(ECPRI_DMA_STATUS_CODE_UNSUP_ETHER_TYPE),

	[ECPRI_DMA_STATUS_CODE_UNSUP_IP_PROT] =
	__stringify(ECPRI_DMA_STATUS_CODE_UNSUP_IP_PROT),

	[ECPRI_DMA_STATUS_CODE_UDP_FLRT_MISS] =
	__stringify(ECPRI_DMA_STATUS_CODE_UDP_FLRT_MISS),

	[ECPRI_DMA_STATUS_CODE_UDP_MAC_ADDR_HIT] =
	__stringify(ECPRI_DMA_STATUS_CODE_UDP_MAC_ADDR_HIT),

	[ECPRI_DMA_STATUS_CODE_QUDP_TRAPPED_PKT_PKT_0] =
	__stringify(ECPRI_DMA_STATUS_CODE_QUDP_TRAPPED_PKT_PKT_0),

	[ECPRI_DMA_STATUS_CODE_QUDP_TRAPPED_PKT_PKT_1] =
	__stringify(ECPRI_DMA_STATUS_CODE_QUDP_TRAPPED_PKT_PKT_1),

	[ECPRI_DMA_STATUS_CODE_QUDP_TRAPPED_PKT_PKT_2] =
	__stringify(ECPRI_DMA_STATUS_CODE_QUDP_TRAPPED_PKT_PKT_2),

	[ECPRI_DMA_STATUS_CODE_QUDP_TRAPPED_PKT_PKT_3] =
	__stringify(ECPRI_DMA_STATUS_CODE_QUDP_TRAPPED_PKT_PKT_3)
};

const char *ecpri_dma_status_code_to_str(enum ecpri_dma_status_code status_code)
{
	return ecpri_dma_status_code_str[status_code];
}

module_exit(ecpri_dma_module_exit);


static int ecpri_dma_lcl_mdm_ssr_notifier_cb(struct notifier_block* this,
	unsigned long code, void* data)
{
	int res = 0;
	DMADBG("SSR: Entry\n");

	if (!ecpri_dma_ctx)
		return NOTIFY_DONE;

	mutex_lock(&ecpri_dma_ctx->lock);
	if (!ecpri_dma_is_ready()) {
		DMAERR("SSR: SSR while driver is not ready\n");
		mutex_unlock(&ecpri_dma_ctx->lock);
		return NOTIFY_DONE;
	}
	mutex_unlock(&ecpri_dma_ctx->lock);

	mutex_lock(&ecpri_dma_ctx->ssr_ctx.lock);

	switch (code) {
#if IS_ENABLED(CONFIG_QCOM_Q6V5_PAS)
	case QCOM_SSR_BEFORE_SHUTDOWN:
#else
	case SUBSYS_BEFORE_SHUTDOWN:
#endif
		DMADBG("SSR: BEFORE_SHUTDOWN Entry\n");
		if (atomic_read(&ecpri_dma_ctx->ssr_ctx.is_ssr) == 1) {
			DMADBG("SSR: Received second BEFORE_SHUTDOWN\n");
			atomic_inc(&ecpri_dma_ctx->ssr_ctx.shutdown_already_down);
			mutex_unlock(&ecpri_dma_ctx->ssr_ctx.lock);
			return NOTIFY_DONE;
		}
		atomic_set(&ecpri_dma_ctx->ssr_ctx.is_ssr, 1);
		atomic_inc(&ecpri_dma_ctx->ssr_ctx.shutdown_ssr);

		DMADBG("SSR: Reset QMI\n");
		res = ecpri_dma_qmi_service_ssr_reset();
		if (res)
		{
			DMAERR("SSR: QMI reset failed with err %d\n", res);
			ecpri_dma_assert();
		}

		DMADBG("SSR: QMI reset complete, HALT Q6 SRC ENDPs\n");
		res = ecpri_dma_halt_q6_endps(ECPRI_DMA_ENDP_DIR_SRC);
		if (res)
		{
			DMAERR("SSR: HALT Q6 SRC ENDPs failed with err %d\n", res);
			ecpri_dma_assert();
		}

		DMADBG("SSR: HALT Q6 SRC ENDPs complete, STOP VFs SRC ENDPs\n");
		res = ecpri_dma_mhi_client_ssr_chs_stop(ECPRI_DMA_ENDP_DIR_SRC);
		if (res)
		{
			DMAERR("SSR: Stop VFs SRC ENDPs failed with err %d\n", res);
			ecpri_dma_assert();
		}

		DMADBG("SSR: VFs SRCs CHs Stopped, HALT Q6 DEST ENDPs\n");
		res = ecpri_dma_halt_q6_endps(ECPRI_DMA_ENDP_DIR_DEST);
		if (res)
		{
			DMAERR("SSR: HALT Q6 DEST ENDPs failed with err %d\n", res);
			ecpri_dma_assert();
		}

		DMADBG("SSR: Q6 Dest CHs Halted, Stop VFs DEST ENDPs\n");
		res = ecpri_dma_mhi_client_ssr_chs_stop(ECPRI_DMA_ENDP_DIR_DEST);
		if (res)
		{
			DMAERR("SSR: Stop Vfs DEST ENDPs failed with err %d\n", res);
			ecpri_dma_assert();
		}

		DMADBG("SSR: VFs Dest CHs Stopped, Notify HOST \n");
		res = ecpri_dma_mhi_client_ssr_notify_host();
		if (res)
		{
			DMAERR("SSR: Notify HOST failed with err %d\n", res);
			ecpri_dma_assert();
		}

		DMADBG("SSR: BEFORE_SHUTDOWN Exit\n");
		break;

#if IS_ENABLED(CONFIG_QCOM_Q6V5_PAS)
	case QCOM_SSR_BEFORE_POWERUP:
#else
	case SUBSYS_BEFORE_POWERUP:
#endif
		DMADBG("SSR: BEFORE_POWERUP Entry\n");
		if (atomic_read(&ecpri_dma_ctx->ssr_ctx.is_ssr) == 0) {
			DMADBG("SSR: Received BEFORE_POWERUP without powerdown\n");
			atomic_inc(&ecpri_dma_ctx->ssr_ctx.powerup_already_up);
			mutex_unlock(&ecpri_dma_ctx->ssr_ctx.lock);
			return NOTIFY_DONE;
		}
		atomic_inc(&ecpri_dma_ctx->ssr_ctx.powerup_ssr);

		DMADBG("SSR: Reset Q6 handshake procedure\n");
		res = ecpri_dma_qmi_service_ssr_reset_q6_handshake();
		if (res)
		{
			DMAERR("SSR: Reset Q6 handshake failed with err %d\n", res);
			ecpri_dma_assert();
		}

		atomic_set(&ecpri_dma_ctx->ssr_ctx.is_ssr, 0);
		DMADBG("SSR: Finished BEFORE_POWERUP\n");
		break;
	default:
		DMADBG("SSR:Unknown SSR Code %d\n", code);
	}

	mutex_unlock(&ecpri_dma_ctx->ssr_ctx.lock);
	DMADBG("SSR: Exit\n");
	return NOTIFY_DONE;
}

MODULE_LICENSE("GPL v2");
MODULE_DESCRIPTION("eCPRI DMA HW device driver");
