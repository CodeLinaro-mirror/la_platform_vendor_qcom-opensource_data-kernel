/*
 * SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */

#ifndef _ECPRI_DMA_I_H_
#define _ECPRI_DMA_I_H_

#include <linux/bitops.h>
#include <linux/export.h>
#include <linux/idr.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/notifier.h>
#include <linux/interrupt.h>
#include <linux/netdevice.h>
#include <linux/errno.h>
#include <linux/ipc_logging.h>
#include <linux/dma-mapping.h>
#include <linux/string.h>
#include <linux/iommu.h>
#include <linux/version.h>
#include <linux/clk.h>
#include <linux/types.h>
#include <linux/mhi_dma.h>
#if (LINUX_VERSION_CODE >= KERNEL_VERSION(5, 9, 0))
#include <linux/qcom-iommu-util.h>
#endif
#include <linux/platform_device.h>
#include <linux/firmware.h>
#include <linux/msm_gsi.h>
#include "ecpri_dma.h"
#include "gsi.h"

#ifndef ECPRI_NO_PRINTS
	#if IS_ENABLED(CONFIG_DEBUG_FS) && !defined(CONFIG_DEBUG_FS)
	#define CONFIG_DEBUG_FS (1)
	#endif

	#if IS_ENABLED(CONFIG_ECPRI_DMA_UT)  && !defined(CONFIG_ECPRI_DMA_UT)
	#define CONFIG_ECPRI_DMA_UT (1)
	#endif
#endif //ECPRI_NO_PRINTS

#define DRV_NAME "ecpri-dma"
#define DRV_SMMU_NAME "ecpri-dma-smmu"
#define DRV_SMMU_GEN_NAME "ecpri-dma-smmu-gen"
#define DRV_SMMU_ETH_NAME "ecpri-dma-smmu-eth"
#define DRV_SMMU_MHI_NAME "ecpri-dma-smmu-mhi"
#define DMA_INT_MAX ((int)(~0U >> 1))
#define DMA_INT_MIN (-DMA_INT_MAX - 1)
#define DMA_UINT32_MAX ((u32)~0U)

#if IS_ENABLED(CONFIG_QCOM_Q6V5_PAS)
#define SUBSYS_LOCAL_MODEM "mpss"
#else
#define SUBSYS_LOCAL_MODEM "modem"
#endif

extern struct ecpri_dma_context *ecpri_dma_ctx;

/** MACROS **/

/*
 * Printing one error message in 5 seconds if multiple error messages
 * are coming back to back.
 */

#define WARNON_RATELIMIT_BURST 1
#define ECPRI_DMA_RATELIMIT_BURST 1
#define pr_err_ratelimited_ecpri_dma(fmt, args...)				\
({									\
	static DEFINE_RATELIMIT_STATE(_rs,				\
				      DEFAULT_RATELIMIT_INTERVAL,	\
				      ECPRI_DMA_RATELIMIT_BURST);		\
									\
	if (__ratelimit(&_rs))						\
		pr_err(fmt, ## args);					\
})

void ecpri_dma_assert(void);

#define ecpri_dma_assert_on(condition)\
do {\
	if (unlikely(condition))\
		ecpri_dma_assert();\
} while (0)

#define DMA_IPC_LOGGING(buf, fmt, args...) \
	do { \
		if (buf) \
			ipc_log_string((buf), fmt, __func__, __LINE__, \
				## args); \
	} while (0)

#ifdef ECPRI_NO_PRINTS
	#define DMADBG(fmt, args...)
#else
	#define DMADBG(fmt, args...) \
		do { \
			pr_debug(DRV_NAME " %s:%d " fmt, __func__, __LINE__, ## args);\
			if (ecpri_dma_ctx) { \
				DMA_IPC_LOGGING(ecpri_dma_ctx->logbuf, \
					DRV_NAME " %s:%d " fmt, ## args); \
				DMA_IPC_LOGGING(ecpri_dma_ctx->logbuf_low, \
					DRV_NAME " %s:%d " fmt, ## args); \
			} \
		} while (0)
#endif

#ifdef ECPRI_NO_PRINTS
	#define DMADBG_LOW(fmt, args...)
#else
	#define DMADBG_LOW(fmt, args...) \
		do { \
			pr_debug(DRV_NAME " %s:%d " fmt, __func__, __LINE__, ##args);\
			if (ecpri_dma_ctx) \
				DMA_IPC_LOGGING(ecpri_dma_ctx->logbuf_low, \
					DRV_NAME " %s:%d " fmt, ## args); \
		} while (0)
#endif

#define DMAERR(fmt, args...) \
	do { \
		pr_err(DRV_NAME " %s:%d " fmt, __func__, __LINE__, ## args);\
		if (ecpri_dma_ctx) { \
			DMA_IPC_LOGGING(ecpri_dma_ctx->logbuf, \
				DRV_NAME " %s:%d " fmt, ## args); \
			DMA_IPC_LOGGING(ecpri_dma_ctx->logbuf_low, \
				DRV_NAME " %s:%d " fmt, ## args); \
		} \
	} while (0)

#define DMAERR_RL(fmt, args...) \
	do { \
		pr_err_ratelimited_ecpri_dma(DRV_NAME " %s:%d " fmt, __func__,\
		__LINE__, ## args);\
		if (ecpri_dma_ctx) { \
			DMA_IPC_LOGGING(ecpri_dma_ctx->logbuf, \
				DRV_NAME " %s:%d " fmt, ## args); \
			DMA_IPC_LOGGING(ecpri_dma_ctx->logbuf_low, \
				DRV_NAME " %s:%d " fmt, ## args); \
		} \
	} while (0)

/** Enums & Defenitions **/

/* Max ENDP ID for eCPRI DMA */
#define ECPRI_DMA_ENDP_NUM_MAX 74

/* Min Dest ENDP ID for eCPRI DMA */
#define ECPRI_DMA_MIN_DEST_ENDP (37)

/* Num of GSIs in HW VER 1 */
#define ECPRI_DMA_NUM_OF_GSI_HW_VER_1_0 1

/* Num of GSIs in HW VER 2 */
#define ECPRI_DMA_NUM_OF_GSI_HW_VER_2_0 3

/* Max Num of GSIs in HW */
#define ECPRI_DMA_MAX_NUM_OF_GSI_HW ECPRI_DMA_NUM_OF_GSI_HW_VER_2_0

/* Defines invalid ENDP ID for eCPRI DMA */
#define ECPRI_DMA_ENDP_INVALID -1

/* Define for IPC log size */
#define ECPRI_DMA_IPC_LOG_PAGES 50

/* Define for GSI event RP allocation */
#define ECPRI_DMA_GSI_EVENT_RP_SIZE 8

/* Define num of EEs supported */
#define ECPRI_DMA_NUM_EE (7)

/* Define for max tramit length*/
#define ECPRI_DMA_DP_MAX_DESC (20)

#define ECPRI_CLK_FREQ(x) (x * 1000 * 1000UL)

/* Define for DMA max nominal clock */
#define ECPRI_DMA_CLK_NOM_MAX (ECPRI_CLK_FREQ(466.50))

/* Define for DMA max turbo clock */
#define ECPRI_DMA_CLK_TUR_MAX (ECPRI_CLK_FREQ(500))

/* Define for GSI max nominal clock */
#define ECPRI_GSI_FAST_CLK_NOM_MAX (ECPRI_CLK_FREQ(500))
#define ECPRI_GSI_FAST_DIV2_CLK_NOM_MAX (ECPRI_CLK_FREQ(250))

/* Define for GSI max turbo clock */
#define ECPRI_GSI_FAST_CLK_TUR_MAX (ECPRI_CLK_FREQ(600))
#define ECPRI_GSI_FAST_DIV2_CLK_TUR_MAX (ECPRI_CLK_FREQ(300))

/* Define for GCC max nominal clock */
#define GCC_AHB_CLK_NOM_MAX (ECPRI_CLK_FREQ(100))
#define GCC_XO_CLK_NOM_MAX (ECPRI_CLK_FREQ(19.20))

/* Exception ENDP defines */
#define ECPRI_DMA_EXCEPTION_RING_SIZE			(256)
#define ECPRI_DMA_DP_EXCEPTION_BUDGET			(16)
#define ECPRI_DMA_DP_EXCEPTION_FH_RX_MAX_CHAIN	(4)

/* ETH supports up to 9K jumbo packet, due to HW limitation
	DMA can overflow to up to 4 buffers, to support 9K on 4 buffers
	each buffer should be at least 2500 */
#define ECPRI_DMA_DP_EXCEPTION_BUFF_SIZE		(2500)

/* DMA Tx Pre-Fetch buffer size change for LTE FH jumbo packets */
#define ECPRI_DMA_PRE_FETCH_CHANGE_SIZE			(0x10)

/* DMA Rate Limiter config for FH perf */
#define ECPRI_DMA_RATE_LIMITER_FH			(0x28)

enum ecpri_dma_smmu_cb_type {
	ECPRI_DMA_SMMU_CB_GEN,
	ECPRI_DMA_SMMU_CB_ETH,
	ECPRI_DMA_SMMU_CB_MHI,
	ECPRI_DMA_SMMU_CB_MAX
};

/*
* ecpri_dma_endp_gsi_tuple - ENDPs data contains ENDP ID and GSI ID
*
* @endp_id: ENDP ID of the connection
* @gsi_id: GSI ID of GSI connection is relevant to
*/
struct ecpri_dma_endp_gsi_tuple {
	u32 endp_id;
	u32 gsi_id;
};

enum ecpri_dma_gsi_id {
	ECPRI_DMA_GSI_ID_0,
	ECPRI_DMA_GSI_ID_1,
	ECPRI_DMA_GSI_ID_2,
	ECPRI_DMA_GSI_NUM_MAX
};

/** Structers **/

struct dma_xbar_cfg_tid {
	u32 dst_link_idx : 2;
	u32 dst_port_dx : 2;
	u32 reserved0 : 28;
};

/* Union definition xbar_cfg_tid */
union dma_xbar_cfg_tid_u {
	struct dma_xbar_cfg_tid def;
	u32 value;
};

/**
 * struct dma_gsi_ep_config - DMA GSI endpoint configurations
 *
 * @valid: ENDP is being used
 * @dma_gsi_chan_num: GSI channel number
 * @dma_if_tlv: number of DMA_IF TLV
 * @dma_if_aos: number of DMA_IF AOS
 * @ee: Execution environment
 * @prefetch_mode: Prefetch mode to be used
 * @prefetch_threshold: Prefetch empty level threshold.
 *  relevant for smart and free prefetch modes.
 * @dir: ENDP direction.
 * @stream_mode: ENDP stream mode - M2M \ S2M \ M2S.
 * @is_nfapi: True if ENDP is nFAPI.
 * @dest: For M2M SRC ENDPs matching DEST, for M2S ENDP matching DEST Stream.
 * @is_exception: True if ENDP is exception endp.
 * @nfapi_dest_vm_id: For M2S nFAPI ENDP matching VM ID.
 * @lte_enable: should this traffic should be configured for LTE
 */
struct dma_gsi_ep_config {
	bool valid;
	int dma_gsi_chan_num;
	int dma_if_tlv;
	int dma_if_aos;
	enum ecpri_dma_ees ee;
	enum gsi_prefetch_mode prefetch_mode;
	uint8_t prefetch_threshold;
	enum ecpri_dma_endp_dir dir;
	enum ecpri_dma_endp_stream_mode stream_mode;
	union dma_xbar_cfg_tid_u tid;
	bool is_nfapi;
	u32 dest;
	bool is_exception;
	enum ecpri_dma_vm_ids nfapi_dest_vm_id;
	bool lte_enable;
};

/**
 * struct ecpri_dma_gsi_ep_mem_info - DMA GSI endpoint memory information
 *
 * @evt_ring_len: ENDP matching GSI event ring length
 * @evt_ring_base_addr: ENDP matching GSI event ring physical base address
 * @evt_ring_base_vaddr: ENDP matching GSI event ring virtual base address
 * @chan_ring_len: ENDP matching GSI transfer ring length
 * @chan_ring_base_addr: ENDP matching GSI transfer ring physical base address
 * @chan_ring_base_vaddr: ENDP matching GSI transfer ring virtual base address
 * @evt_ring_rp_addr: ENDP matching GSI event ring RP physical base address
 * @evt_ring_rp_vaddr: ENDP matching GSI event ring RP virtual base address
 */
struct ecpri_dma_gsi_ep_mem_info {
	u32 evt_ring_len;
	u64 evt_ring_base_addr;
	void *evt_ring_base_vaddr;
	u32 chan_ring_len;
	u64 chan_ring_base_addr;
	void *chan_ring_base_vaddr;
	u64 evt_ring_rp_addr;
	void *evt_ring_rp_vaddr;
};

/**
 * struct ecpri_dma_exception_stats - DMA exception statistics
 *
 * @num_of_pkts_received: Number of packets which were routed to exception ENDP
 * @num_of_bytes_received: Total number of bytes of these packets
 */
struct ecpri_dma_exception_stats {
	u32 num_of_pkts_received;
	u32 num_of_bytes_received;
	u32 exception_status_statistics[ECPRI_DMA_STATUS_CODE_MAX];
};

/**
 * struct ecpri_dma_exception_context - DMA exception info
 *
 * exception_endp - tuple with GSI ID and ENDP ID for exception ENDP
 * ecpri_dma_exception_wq - WQ to handle buffers replenish
 * exception_stats - histogram of status codes arrived on exception ENDP
 * exception_spinlock - spinlock protecting exception resources
 * exception_pkt_idx - index of current exception packet
 * exception_pkts_arr - array of pointers to exception packets
 * exception_pkts - array of exception packets
 * exception_buffs_ptr_arr - array of pointers to buffers
 * exception_buffs - array of buffers
 * ep - exception endp context pointer
 */
struct ecpri_dma_exception_context {
	struct ecpri_dma_endp_gsi_tuple exception_endp;
	struct workqueue_struct* ecpri_dma_exception_wq;
	struct ecpri_dma_exception_stats exception_stats;
	spinlock_t exception_spinlock;
	u32 exception_pkt_idx;
	struct ecpri_dma_pkt*
		exception_pkts_arr[ECPRI_DMA_EXCEPTION_RING_SIZE];
	struct ecpri_dma_pkt exception_pkts[ECPRI_DMA_EXCEPTION_RING_SIZE];
	struct ecpri_dma_mem_buffer*
		exception_buffs_ptr_arr[ECPRI_DMA_EXCEPTION_RING_SIZE];
	struct ecpri_dma_mem_buffer exception_buffs[ECPRI_DMA_EXCEPTION_RING_SIZE];
	struct ecpri_dma_endp_context* ep;
};

/**
 * struct ecpri_dma_endp_context - DMA end point context
 * @valid: flag indicating id EP context is valid
 * @gsi_id: ID of GSI current endp related
 * @endp_id: ID of current endp
 * @hdl: connection handle
 * @gsi_ep_cfg: GSI EP configuration
 * @gsi_chan_hdl: EP's GSI channel handle
 * @gsi_evt_ring_hdl: EP's GSI channel event ring handle
 * @gsi_mem_info: EP's GSI channel rings info
 * @chan_scratch: EP's GSI channel scratch info
 * @dst_endp_index: destination EP index
 * @notify_comp: client specific CB for ENDP completion events
 *						notification
 * @curr_polling_state: Current chanel polling mode, relavent only for Rx CHs
 * @ring_length: EP's GSI channel ring size.
 * @disconnect_in_progress: Indicates client disconnect in progress.
 * @int_modt: EP interrupt moderation timer configuration
 * @int_modc: EP interrupt moderation counter configuration
 * @buff_size: EP buffer size
 * @page_order: EP buffer size page order
 * @use_msi: True if EP uses MSI interrupts
 * @is_over_ocie: True if EP rings are over PCIe
 * @is_endp_mhi_l2: True if in MHI protocol for L2
 * @eventless_endp: True if ENDP doesn't have an event ring
 * @outstanding_pkt_list: List of currently outstanding packets
 * @curr_outstanding_num: Size of the outstanding packets list
 * @completed_pkt_list: List of currently completed packets waiting to be
 *						handled
 * @curr_completed_num: Size of the completed packets list
 * @available_outstanding_pkts_cache: Cache for outstanding pkts wrappers alloc
 * @available_outstanding_pkts_list: List of pkt wrappers ready to be used
 * @avail_outstanding_pkts: Size of the ready pkt wrappers list
 * @xmit_eot_cnt: atomic var to keep track of completed packets
 * @total_pkts_recv: EP statistics regarding number of packets received
 * @total_pkts_sent: EP statistics regarding number of packets sent
 * @total_bytes_sent: EP statistics regarding number of bytes sent
 * @tasklet: EP tasklet to handle completion notification
 * @spinlock: EP lock to sync accesses to EP resources
 * @l2_mhi_channel_ptr: Pointer to the MHI Channel CTX
 * @dynamic_vf_enabled: Indicating this is a memcpy ENDP with dynamic VF
 * @tx_pre_header_enabled: Indicating whether tx pre header was enabled
 * (tx endp only)
 * @total_bytes_recv: EP statistics regarding number of bytes received
 * @enable_tx_poll: Determines if client is expected to poll Tx completions
 * @cb_ptr: endpoint's memory context bank pointer
 * @ssr_in_progress: SSR impacted ENDP
 *
 */
struct ecpri_dma_endp_context {
	bool valid;
	u32 gsi_id;
	u32 endp_id;
	u32 hdl;
	const struct dma_gsi_ep_config *gsi_ep_cfg;
	unsigned long gsi_chan_hdl;
	unsigned long gsi_evt_ring_hdl;
	struct ecpri_dma_gsi_ep_mem_info gsi_mem_info;
	union __packed gsi_channel_scratch chan_scratch;
	u32 dst_endp_index;
	void (*notify_comp)(
		struct ecpri_dma_endp_context *endp,
		struct ecpri_dma_pkt_completion_wrapper **comp_pkt,
		u32 num_of_completed);
	atomic_t curr_polling_state;
	int ring_length;
	atomic_t disconnect_in_progress;
	u32 int_modt;
	u32 int_modc;
	u32 buff_size;
	u32 page_order;
	bool use_msi;
	bool is_over_pcie;
	bool disable_overflow_event;
	bool is_endp_mhi_l2;
	bool eventless_endp;
	struct list_head outstanding_pkt_list;
	u32 curr_outstanding_num;
	struct list_head completed_pkt_list;
	u32 curr_completed_num;
	struct kmem_cache *available_outstanding_pkts_cache;
	struct list_head available_outstanding_pkts_list;
	u32 avail_outstanding_pkts;
	atomic_t xmit_eot_cnt;
	u32 total_pkts_recv;
	u32 total_pkts_sent;
	u32 total_bytes_sent;
	struct tasklet_struct tasklet;
	spinlock_t spinlock;
	void* l2_mhi_channel_ptr;
	bool dynamic_vf_enabled;
	bool tx_pre_header_enabled;
	u32 total_bytes_recv;
	bool enable_tx_poll;
	struct ecpri_dma_smmu_cb_ctx *cb_ptr;
	bool ssr_in_progress;
	bool align_ring_mem;
};

/**
 * struct ecpri_dma_smmu_cb_ctx - DMA SMMU context bank context
 * @valid: is CB valid
 * @dev: device associated with the CB
 * @iommu_domain: the IO mmu domain associated with the CB
 * @va_start: CB virtual address start
 * @va_size: CB virtual address space size
 * @va_end: CB virtual address end of range
 * @shared: is CB shared
 * @is_cache_coherent: Does CB supprt cache coherency
 */
struct ecpri_dma_smmu_cb_ctx {
	bool valid;
	struct device *dev;
	struct iommu_domain *iommu_domain;
	u64 va_start;
	u64 va_size;
	u64 va_end;
	bool shared;
	bool is_cache_coherent;
};

struct ecpri_dma_exception_replenish_work_wrap {
	struct work_struct replenish_work;
	u32 num_to_replenish;
	void *private_data;
};

struct ecpri_dma_clks {
	struct clk* gcc_qmip_ecpri_dma0;
	struct clk* gcc_qmip_ecpri_dma1;
	struct clk* gcc_qmip_ecpri_gsi;
	struct clk* gcc_ddrss_ecpri_dma;
	struct clk* gcc_aggre_noc_ecpri_gsi;
	struct clk* gcc_aggre_noc_ecpri_dma;
	struct clk* gcc_ecpri_noc_ahb;
	struct clk* gcc_ecpri_ahb;
	struct clk* gcc_ecpri_xo;
	struct clk* ecpri_cc_ecpri_fr;
	struct clk* ecpri_cg_clk;
	struct clk* dma_clk;
	struct clk* dma_noc_clk;
	struct clk* dma_fast_clk;
	struct clk* dma_fast_div2_clk;
	struct clk* dma_fast_div2_noc_clk;
	struct clk* dma_nfapi_axi_clk;
	struct clk* gcc_ddrss_ecpri_gsi;
};

struct ecpri_dma_icc_paths {
	struct icc_path* dma_to_ddr;
	struct icc_path* gsi_to_ddr;
	struct icc_path* appss_to_dma;
};

struct ecpri_dma_ssr_ctx {
	void* lcl_mdm_subsys_notify_handle;
	struct mutex lock;
	atomic_t is_ssr;
	atomic_t shutdown_already_down;
	atomic_t shutdown_ssr;
	atomic_t powerup_already_up;
	atomic_t powerup_ssr;
};

 /**
  * struct ecpri_dma_context - DMA context
  * @lock: General lock to protect sensetive resources
  * @logbuf: ipc log buffer for high priority messages
  * @logbuf_low: ipc log buffer for low priority messages
  * @ecpri_hw_ver: type of eCPRI HW type (e.g. eCPRI 1.0 etc')
  * @hw_flavor: current HW flavor (Ru \ Du - L2 \ Du - PCIe)
  * @master_pdev: platform device used to register with the kernel
  * @pdev: device used for DTSi parsing and memory allocations
  * @num_smmu_cb_probed: number of smmu already probed
  * @max_num_smmu_cb: number of smmu s1 cb supported
  * @s1_bypass_arr: smmu bypass array
  * @mmio: memory mapping of eCPRI register addresses
  * @ecpri_dma_cfg_offset: offset from eCPRI_DMA_WRAPPER_BASE to DMA registers
  * @ecpri_dma_mem_base: DMA registers memory base address
  * @ecpri_dma_mem_size: DMA registers memory size
  * @gsi_mem_base: GSI registers memory base address
  * @gsi_mem_size: GSI registers memory size
  * @pcie_intcntrlr_mem_base: PCIe registers memory base address
  * @pcie_intcntrlr_mem_size: PCIe registers memory size
  * @ecpri_dma_irq: DMA IRQ line number
  * @gsi_irq: GSI IRQ line numbers
  * @pcie_irq: PCIe IRQ line number
  * @use_uefi_boot: use uefi loading for GSI FW
  * @dma_initialization_complete:	True once DMA init is complete and DMA is
  *									ready to be used
  * @ecpri_dma_ready_cb_list: List of CBs to invoke once DMA driver is ready
  * @ee: Execution Enviorment ID
  * @testing_mode: True if driver is in testing mode
  * @is_device_crashed: True if device has crashed
  * @gsi_ver: GSI HW version
  * @gsi_dev_hdl: GSI device handle
  * @ecpri_dma_num_endps: Number of endps
  * @endp_map: ENDP configuration mapping matching to current flavor & version
  * @endp_ctx: ENDP context array
  * @ecpri_dma_smmu_cb: pointer to DMA's SMMU context banks
  * @ssr_ctx: SSR context
  */
struct ecpri_dma_context {
	struct mutex lock;
	void *logbuf;
	void *logbuf_low;
	enum ecpri_hw_ver ecpri_hw_ver;
	enum ecpri_hw_flavor hw_flavor;
	struct platform_device *master_pdev;
	struct device *pdev;
	u32 num_smmu_cb_probed;
	u32 max_num_smmu_cb;
	bool s1_bypass_arr[ECPRI_DMA_SMMU_CB_MAX];
	void __iomem *mmio;
	u32 ecpri_dma_cfg_offset;
	u32 ecpri_dma_mem_base;
	u32 ecpri_dma_mem_size;
	u32 gsi_mem_base;
	u32 gsi_mem_size;
	u32 pcie_intcntrlr_mem_base;
	u32 pcie_intcntrlr_mem_size;
	u32 ecpri_dma_irq;
	u32 gsi_irq[ECPRI_DMA_MAX_NUM_OF_GSI_HW][ECPRI_DMA_NUM_EE];
	u32 pcie_irq;
	bool use_uefi_boot;
	bool dma_initialization_complete;
	struct list_head ecpri_dma_ready_cb_list;
	u32 ee;
	bool testing_mode;
	bool is_device_crashed;
	enum gsi_ver gsi_ver;
	unsigned long gsi_dev_hdl;
	u32 ecpri_dma_num_endps;
	const struct dma_gsi_ep_config (*endp_map)[ECPRI_DMA_GSI_NUM_MAX]
		[ECPRI_DMA_ENDP_NUM_MAX];
	struct ecpri_dma_endp_context
		endp_ctx[ECPRI_DMA_GSI_NUM_MAX][ECPRI_DMA_ENDP_NUM_MAX];
	struct ecpri_dma_exception_context exception_ctx;
	struct ecpri_dma_clks clks;
	struct ecpri_dma_icc_paths icc_paths;
	u32 num_of_gsi;
	struct mutex mhi_memcpy_setup_lock;
	struct ecpri_dma_smmu_cb_ctx *ecpri_dma_smmu_cb;
	struct ecpri_dma_ssr_ctx ssr_ctx;
};

/**
  * struct ecpri_dma_plat_drv_res - DMA platform results
  * Used to parse DTSi
  */
struct ecpri_dma_plat_drv_res {
	enum ecpri_hw_ver ecpri_hw_ver;
	enum ecpri_hw_flavor hw_flavor;
	u32 ecpri_dma_mem_base;
	u32 ecpri_dma_mem_size;
	u32 gsi_mem_base;
	u32 gsi_mem_size;
	u32 pcie_intcntrlr_mem_base;
	u32 pcie_intcntrlr_mem_size;
	u32 ecpri_dma_irq;
	u32 gsi_irq[ECPRI_DMA_MAX_NUM_OF_GSI_HW][ECPRI_DMA_NUM_EE];
	u32 pcie_irq;
	u32 ee;
	u32 max_num_smmu_cb;
	u32 ecpri_dma_cfg_offset;
	bool use_uefi_boot;
	bool testing_mode;
};

/**
 * struct ecpri_dma_ready - eCPRI DMA readiness parameters
 *
 * @notify: eCPRI DMA client ready callback notifier
 * @userdata: userdata for DMA ready cb
 */
struct ecpri_dma_ready {
	ecpri_dma_ready_cb notify;
	void *userdata;
};

/**
 * struct ecpri_dma_ready_cb_wrapper - List node for DMA ready CBs
 *
 * @link: List member
 * @info: DMA ready CB parameters
 */
struct ecpri_dma_ready_cb_wrapper {
	struct list_head link;
	struct ecpri_dma_ready info;
};

struct ecpri_dma_ecpri_endp_cfg_xbar_fields {
	u32 dest_stream;
	u32 xbar_tid;
	u32 xbar_tuser;
	u32 l2_segmentation_en;
	u32 loopback_en;
	u32 pre_hdr_en;
	u32 nfapi_without_offload;
};

struct ecpri_dma_ecpri_testbus_ctrl_fields {
	u32 sel;
	u32 sel_internal;
};

struct ecpri_dma_ecpri_endp_exception_channel_fields {
	u32 channel;
	u32 gid;
	u32 enable;
};

struct ecpri_dma_ecpri_dpl_trig_ctrl_fields {
	u32 b_enable;
	u32 b_width;
	u32 b_location;
	u32 a_enable;
	u32 a_width;
	u32 a_location;
	u32 dst_channel;
	u32 dst_gid;
};

struct ecpri_dma_ecpri_dpl_cfg_fields {
	u32 dpl_mtu;
	u32 dpl_select;
	u32 dpl_tre_mirror_en;
	u32 dpl_flush_clr;
	u32 dpl_flush_pkt;
};

struct ecpri_dma_ecpri_tpdm_cfg_fields {
	u32 record_type;
	u32 record_rate;
	u32 record_channel;
	u32 record_gid;
	u32 record_en;
	u32 unit_en;
};

struct ecpri_dma_ecpri_nso_dbg_cntxt_info_1_fields {
	u32 eng_state;
	u32 src_id;
	u32 size;
	u32 num_of_sectors;
	u32 last;
	u32 msg_too_long;
	u32 gsi_id;
	u32 jumbo_pkt_en;
	u32 nfapi_hdr_valid;
};

/** Functions **/

typedef void (*client_notify_comp)(
	struct ecpri_dma_endp_context *endp,
	struct ecpri_dma_pkt_completion_wrapper **comp_pkt,
	u32 num_of_completed);

struct ecpri_dma_ecpri_endp_alloc_params {
	u32 gsi_id;
	int endp_id;
	u32 ring_length;
	struct ecpri_dma_moderation_config *mod_cfg;
	bool is_over_pcie;
	client_notify_comp notify_comp;
	enum ecpri_dma_smmu_cb_type cb_to_use;
	bool enable_tx_poll;
	bool align_ring_mem;
};

/**
 * ecpri_dma_register_ready_cb() - Register ready CBs with DMA driver
 * @ecpri_dma_ready_cb:	[in] CB function to be called once DMA driver is ready
 * @user_data: [in] User data to be sent when invoking the CB function
 *
 * Returns:	0 on success, -EEXIST if driver is already ready,
 * other negative on failure
 */
int ecpri_dma_register_ready_cb(void (*ecpri_dma_ready_cb)(void *user_data),
	void *user_data);

//TODO: Add documentation to all suspend functions below
int ecpri_dma_ap_suspend(struct device *dev);
int ecpri_dma_ap_resume(struct device *dev);

void *ecpri_dma_get_ipc_logbuf(void);
void *ecpri_dma_get_ipc_logbuf_low(void);

int ecpri_dma_alloc_endp(struct ecpri_dma_ecpri_endp_alloc_params *params);
int ecpri_dma_start_endp(struct ecpri_dma_endp_context *endp_cfg);
int ecpri_dma_stop_endp(struct ecpri_dma_endp_context *endp_cfg);
int ecpri_dma_reset_endp(struct ecpri_dma_endp_context *endp_cfg);
int ecpri_dma_dealloc_endp(struct ecpri_dma_endp_context *endp_cfg);
int ecpri_dma_get_endp_stats(struct ecpri_dma_endp_context* ep,
	struct ecpri_dma_endp_statistics* stats);
int ecpri_dma_halt_q6_endps(enum ecpri_dma_endp_dir dir);
int ecpri_dma_advance_outstanding_list(struct ecpri_dma_endp_context* ep);
u32 ecpri_dma_get_num_to_advance(struct ecpri_dma_endp_context* ep);

struct ecpri_dma_smmu_cb_ctx *ecpri_dma_get_smmu_ctx(
	enum ecpri_dma_smmu_cb_type cb_type);

#endif /* _ECPRI_DMA_I_H_ */
