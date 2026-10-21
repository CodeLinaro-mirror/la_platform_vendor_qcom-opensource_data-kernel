//SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2022 Qualcomm Innovation Center, Inc. All rights reserved.
 */ 

#include <linux/init.h>
#include <linux/module.h>

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/types.h>
#include <linux/fcntl.h>
#include <linux/gfp.h>
#include <linux/interrupt.h>
#include <linux/ioport.h>
#include <linux/in.h>
#include <linux/string.h>
#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/netdevice.h>
#include <linux/etherdevice.h>
#include <linux/skbuff.h>
#include <linux/platform_device.h>
#include <linux/dma-mapping.h>
#include <linux/bitrev.h>
#include <linux/slab.h>

#include <linux/moduleparam.h>

#include <linux/sched.h>
#include <linux/kernel.h> /* printk() */
#include <linux/slab.h> /* kmalloc() */
#include <linux/errno.h>  /* error codes */
#include <linux/types.h>  /* size_t */
#include <linux/interrupt.h> /* mark_bh */

#include <linux/in.h>
#include <linux/netdevice.h>   /* struct device, and other headers */
#include <linux/etherdevice.h> /* eth_type_trans */
#include <linux/ip.h>          /* struct iphdr */
#include <linux/tcp.h>         /* struct tcphdr */
#include <linux/skbuff.h>

#include "mtip.h"
#include "mtip_logging.h"
#include "mtip_device.h"
#include "mtip_dma.h"
#include "mtip_mac.h"
#include "mtip_workq.h"
#include "mtip_ptp.h"

/*
 * initialize the ptp data structures for a link index
 */
int mtip_ptp_initialize(u32 link_index)
{
    mtip_ptp_tx_ts_lock_init(link_index);

    mtip_ptp_tx_ts_list_initialize(link_index);
    mtip_ptp_tx_ts_skb_list_initialize(link_index);
    return 0;
}

void mtip_ptp_finalize(u32 link_index)
{
    mtip_ptp_tx_ts_list_finalize(link_index);
    mtip_ptp_tx_ts_skb_list_finalize(link_index);
}

/**
 * Handle the hwtstamp ioctl
 */
int mtip_ptp_handle_hwtstamp_ioctl(struct ifreq *ifr, u32 link_index)
{
    struct hwtstamp_config config;

    CSMLOGDBG("hwtstamp ioctl received link_index: %d\n", link_index);

    if (copy_from_user(&config, ifr->ifr_data,
               sizeof(struct hwtstamp_config))) {
        // not able to copy from user
        return -EFAULT;
    }

    // check the flags
    if (config.flags) {
        return -EINVAL;
    }

    // check if TS is to be turned on or off
    if (config.tx_type == HWTSTAMP_TX_OFF) {

        CSMLOGDBG("Received an ioctl to disable HW Time stamping for link_index: %d\n", link_index);

        // set PTP TS disbled for the interface
        platform_driver_priv->mtip_links[link_index]->ptp_ts_enabled = false;
    }
    else if (config.tx_type == HWTSTAMP_TX_ON) {

        CSMLOGDBG("Received an ioctl to enable HW Time stamping for link_index: %d\n", link_index);

        // set PTP TS enabled for the interface
        platform_driver_priv->mtip_links[link_index]->ptp_ts_enabled = true;
    }
    else {
        return -ERANGE;
    }
    return 0;
}

// resolve the differences between the skb and timestamp queues
// called in the context of ts_lock
void mtip_ptp_resolve_queues(u32 link_index)
{
    u8 read_ts_seq_num;
    u8 pkt_ts_seq_num;
    struct sk_buff* skb = NULL;
    enum mtip_device_mode_enum mode = platform_driver_priv->devices.mode;
    bool loopflag = true;
    int skb_list_size;
    int ts_list_size;
    u32 timestamp_secs;
    u32 timestamp_nsecs;

    if ((mode == MTIP_DEVICE_RU) || (mode == MTIP_DEVICE_DU)) 
    {
        // we should not run into this on V1
        CSMLOGPTP("resolve queues called for V1!");
    }

    // loop through pending skbs and find matching timestamps
    while (loopflag) 
    {
        skb_list_size = mtip_ptp_tx_ts_skb_list_size(link_index);
        ts_list_size = mtip_ptp_tx_ts_list_size(link_index);

        CSMLOGPTP("PTP resolving queues: skbs: %d, ts: %d", skb_list_size, ts_list_size);

        // pop the top skb
        mtip_ptp_tx_ts_skb_list_pop(link_index, &skb, &pkt_ts_seq_num);

        // the timestamp list can only be later than or equal to skb list
        // peek the top of the timestamp list
        mtip_ptp_tx_ts_list_peek(link_index, &timestamp_secs, &timestamp_nsecs, &read_ts_seq_num);

        // check if the sequence numbers match
        if (read_ts_seq_num == pkt_ts_seq_num) 
        {
            // pop the timestamp
            mtip_ptp_tx_ts_list_pop(link_index, &timestamp_secs, &timestamp_nsecs, &read_ts_seq_num);

            // set the timestamp of the skb
            mtip_ptp_set_tx_timestamp(skb, timestamp_secs, timestamp_nsecs);
        }
        else
        {
            CSMLOGPTP("detected skb loss pkt seq num: %d, ts seq num: %d", pkt_ts_seq_num, read_ts_seq_num);

            // set the timestamp of the skb to 0
            // this will be ignored by the app
            mtip_ptp_set_tx_timestamp(skb, 0, 0);
        }

        // free the skb
        CSMLOGPTP("freeing skb: len: %d\n", skb->len);

        dev_kfree_skb(skb);
        skb = NULL;

        // exit the loop if there are no more skbs or timestamps
        if ((mtip_ptp_tx_ts_skb_list_size(link_index) == 0) || (mtip_ptp_tx_ts_list_size(link_index) == 0))
        {
            loopflag = false;
            break;
        }
    }
}

void mtip_ptp_tx_ts_lock_init(u32 link_index)
{
    spin_lock_init(&platform_driver_priv->mtip_links[link_index]->ptp_lock);
    //mutex_init(&platform_driver_priv->mtip_links[link_index]->dev_lock);
}

void mtip_ptp_tx_ts_lock_acquire(u32 link_index)
{
    spin_lock_irqsave(&platform_driver_priv->mtip_links[link_index]->ptp_lock, platform_driver_priv->mtip_links[link_index]->flags);
    //mutex_lock(&platform_driver_priv->mtip_links[link_index]->dev_lock);
}

void mtip_ptp_tx_ts_lock_release(u32 link_index)
{
    spin_unlock_irqrestore(&platform_driver_priv->mtip_links[link_index]->ptp_lock, platform_driver_priv->mtip_links[link_index]->flags);
    //mutex_unlock(&platform_driver_priv->mtip_links[link_index]->dev_lock);
}

int mtip_ptp_tx_ts_list_initialize(u32 link_index)
{
    struct mtip_tx_ts_list *listptr = &platform_driver_priv->mtip_links[link_index]->tx_ts_list;

   // initialize the head
    INIT_LIST_HEAD(&listptr->head);

   listptr->count = 0;
   return 0;
}

int mtip_ptp_tx_ts_list_finalize(u32 link_index)
{
   u8 tmp_ts_seq_num = 0;
   u32 timestamp_secs;
   u32 timestamp_nsecs;

   CSMLOGINFO("Flushing pending tx_ts_list\n");
   // Aquire the ptp lock
   mtip_ptp_tx_ts_lock_acquire(link_index);

   while(mtip_ptp_tx_ts_list_size(link_index)!=0)
   {
      // pop the timestamp
      mtip_ptp_tx_ts_list_pop(link_index, &timestamp_secs, &timestamp_nsecs, &tmp_ts_seq_num);
   }

   // release the ptp lock
   mtip_ptp_tx_ts_lock_release(link_index);
   return 0;
}

int mtip_ptp_tx_ts_list_size(u32 link_index)
{
   int rv;
   struct mtip_tx_ts_list *listptr = &platform_driver_priv->mtip_links[link_index]->tx_ts_list;

   rv = listptr->count;
   return rv;
}

void mtip_msg5_tx_ts_set(struct mtip_time_stamp time_stamp)
{
	platform_driver_priv->msg5_time_stamp = time_stamp;
}
struct mtip_time_stamp mtip_msg5_tx_ts_get(void)
{
	return platform_driver_priv->msg5_time_stamp; 
}
void mtip_msg5_tx_ts_clear(void)
{
	platform_driver_priv->msg5_time_stamp.tstamp_secs = 0;
	platform_driver_priv->msg5_time_stamp.tstamp_nsecs = 0;
}
bool is_valid_mtip_msg5_tx_ts_time_stamp_exist(void)
{
	if(platform_driver_priv->msg5_time_stamp.tstamp_secs ||
			platform_driver_priv->msg5_time_stamp.tstamp_nsecs)
		return true;
	return false;
}
int mtip_ptp_tx_ts_list_push(u32 link_index, u32 tstamp_secs, u32 tstamp_nsecs, u8 ts_seq_num)
{
   int rv = 0;
   struct mtip_tx_ts_node* node = NULL;
   struct mtip_tx_ts_list *listptr = &platform_driver_priv->mtip_links[link_index]->tx_ts_list;

   // allocate a workq node
   node = kmalloc(sizeof(struct mtip_tx_ts_node), GFP_ATOMIC);

   // HANDLE THE ERROR
   if (node == NULL) 
   {
      rv = -ENOMEM;
      goto out;
   }

   // init the list
   INIT_LIST_HEAD(&node->list);

   node->tstamp_secs = tstamp_secs;
   node->tstamp_nsecs = tstamp_nsecs;
   node->ts_seq_num = ts_seq_num;

   list_add_tail(&node->list, &listptr->head);
   ++listptr->count;

out:
   return rv;
}

int mtip_ptp_tx_ts_list_pop(u32 link_index, u32* tstamp_secs, u32* tstamp_nsecs, u8* ts_seq_num)
{
   int rv = 0;
   struct mtip_tx_ts_node* tmp;
   struct mtip_tx_ts_list *listptr = &platform_driver_priv->mtip_links[link_index]->tx_ts_list;

   rv = mtip_ptp_tx_ts_list_size(link_index);

   if (rv <= 0)
   {
      return -1;
   }

   // get the first entry
   tmp = list_entry(listptr->head.next, struct mtip_tx_ts_node, list);

   if (!list_empty(&listptr->head)) 
   {
      // delete the head
      list_del(&tmp->list);

      --listptr->count;
   }
   else {
      rv = -1;
   }

   if (rv == -1) 
   {
      CSMLOGERR("workq list is empty... mismatch with count\n");
   }
   else
   {
      *tstamp_secs = tmp->tstamp_secs;
      *tstamp_nsecs = tmp->tstamp_nsecs;
      *ts_seq_num = tmp->ts_seq_num;

      // free the node
      kfree(tmp);
   }
   return rv;
}

int mtip_ptp_tx_ts_list_peek(u32 link_index, u32* tstamp_secs, u32* tstamp_nsecs, u8* ts_seq_num)
{
   int rv = 0;
   struct mtip_tx_ts_node* tmp;
   struct mtip_tx_ts_list *listptr = &platform_driver_priv->mtip_links[link_index]->tx_ts_list;

   rv = mtip_ptp_tx_ts_list_size(link_index);

   if (rv <= 0)
   {
      return -1;
   }

   // get the first entry
   tmp = list_entry(listptr->head.next, struct mtip_tx_ts_node, list);

   if (!list_empty(&listptr->head)) 
   {
       *tstamp_secs = tmp->tstamp_secs;
       *tstamp_nsecs = tmp->tstamp_nsecs;
       *ts_seq_num = tmp->ts_seq_num;
   }
   else 
   {
       CSMLOGERR("workq list is empty... mismatch with count\n");
       rv = -1;
   }
   return rv;
}

int mtip_ptp_tx_ts_skb_list_initialize(u32 link_index)
{
    struct mtip_tx_ts_skb_list *listptr = &platform_driver_priv->mtip_links[link_index]->tx_ts_skb_list;

   // initialize the head
    INIT_LIST_HEAD(&listptr->head);

   listptr->count = 0;
   return 0;
}

int mtip_ptp_tx_ts_skb_list_finalize(u32 link_index)
{
   struct sk_buff* tmp_skb = NULL;
   u8 skb_ts_seq_num = 0;

   CSMLOGINFO("Flushing pending tx_ts_skb_list\n");
   // Aquire the ptp lock
   mtip_ptp_tx_ts_lock_acquire(link_index);

   while(mtip_ptp_tx_ts_skb_list_size(link_index) != 0)
   {
      // pop the skbs
      mtip_ptp_tx_ts_skb_list_pop(link_index, &tmp_skb, &skb_ts_seq_num);
   }

   // release the ptp lock
   mtip_ptp_tx_ts_lock_release(link_index);
   return 0;
}

int mtip_ptp_tx_ts_skb_list_size(u32 link_index)
{
   int rv;
   struct mtip_tx_ts_skb_list *listptr = &platform_driver_priv->mtip_links[link_index]->tx_ts_skb_list;

   rv = listptr->count;
   return rv;
}

int mtip_ptp_tx_ts_skb_list_push(u32 link_index, struct sk_buff *skb, u8 ts_seq_num)
{
   int rv = 0;
   struct mtip_tx_ts_skb_node* node = NULL;
   struct mtip_tx_ts_skb_list *listptr = &platform_driver_priv->mtip_links[link_index]->tx_ts_skb_list;

   // allocate a workq node
   node = kmalloc(sizeof(struct mtip_tx_ts_skb_node), GFP_ATOMIC);

   // HANDLE THE ERROR
   if (node == NULL) 
   {
      rv = -ENOMEM;
      goto out;
   }

   // init the list
   INIT_LIST_HEAD(&node->list);

   node->skb = skb;
   node->ts_seq_num = ts_seq_num;

   list_add_tail(&node->list, &listptr->head);
   ++listptr->count;

out:
   return rv;
}

void mtip_msg5_tx_ts_skb_set(struct sk_buff *skb)
{
	/*
	 * if a skb already exist, free it
	 */
	if(platform_driver_priv->msg5_skb_buff){
		dev_kfree_skb(platform_driver_priv->msg5_skb_buff);
	}
	platform_driver_priv->msg5_skb_buff = skb;	
}
struct sk_buff * mtip_msg5_tx_ts_skb_get(void)
{
	return platform_driver_priv->msg5_skb_buff;
}
void mtip_msg5_tx_ts_skb_clear(void)
{
   if(platform_driver_priv->msg5_skb_buff){
      dev_kfree_skb(platform_driver_priv->msg5_skb_buff);
   }
   platform_driver_priv->msg5_skb_buff = NULL;
}
bool is_valid_mtip_msg5_tx_ts_skb_exist(void)
{
   if(platform_driver_priv->msg5_skb_buff)
      return true;
   return false;
}

void mtip_ptp_tx_ts_skb_set(struct sk_buff *skb, uint32_t link, uint32_t seq_num)
{
   if(platform_driver_priv->mtip_links[link]->tstamp_info.skb[seq_num])
      dev_kfree_skb(platform_driver_priv->mtip_links[link]->tstamp_info.skb[seq_num]);

   platform_driver_priv->mtip_links[link]->tstamp_info.skb[seq_num] = skb;
}

struct sk_buff *mtip_ptp_tx_ts_skb_get(uint32_t link, uint32_t seq_num)
{
   return platform_driver_priv->mtip_links[link]->tstamp_info.skb[seq_num]; 
}

void mtip_ptp_tx_ts_skb_clear(uint32_t link, uint32_t seq_num)
{
   if(platform_driver_priv->mtip_links[link]->tstamp_info.skb[seq_num])
      dev_kfree_skb(platform_driver_priv->mtip_links[link]->tstamp_info.skb[seq_num]);
   platform_driver_priv->mtip_links[link]->tstamp_info.skb[seq_num] = NULL;

}

bool mtip_is_valid_mtip_ptp_tx_ts_skb_exist(uint32_t link, uint32_t seq_num)
{
   if(platform_driver_priv->mtip_links[link]->tstamp_info.skb[seq_num])
      return true;
   return false;
}

int mtip_ptp_tx_ts_skb_list_pop(u32 link_index, struct sk_buff **skb, u8* ts_seq_num)
{
   int rv = 0;
   struct mtip_tx_ts_skb_node* tmp;
   struct mtip_tx_ts_skb_list *listptr = &platform_driver_priv->mtip_links[link_index]->tx_ts_skb_list;

   rv = mtip_ptp_tx_ts_skb_list_size(link_index);

   if (rv <= 0)
   {
      return -1;
   }

   // get the first entry
   tmp = list_entry(listptr->head.next, struct mtip_tx_ts_skb_node, list);

   if (!list_empty(&listptr->head)) 
   {
      // delete the head
      list_del(&tmp->list);

      --listptr->count;
   }
   else {
      rv = -1;
   }

   if (rv == -1) 
   {
      CSMLOGERR("workq list is empty... mismatch with count\n");
   }
   else
   {
      *skb = tmp->skb;
      *ts_seq_num = tmp->ts_seq_num;

      // free the node
      kfree(tmp);
   }
   return rv;
}

int mtip_ptp_tx_ts_skb_list_peek(u32 link_index, struct sk_buff **skb, u8* ts_seq_num)
{
   int rv = 0;
   struct mtip_tx_ts_skb_node* tmp;
   struct mtip_tx_ts_skb_list *listptr = &platform_driver_priv->mtip_links[link_index]->tx_ts_skb_list;

   rv = mtip_ptp_tx_ts_skb_list_size(link_index);

   if (rv <= 0)
   {
      return -1;
   }

   // get the first entry
   tmp = list_entry(listptr->head.next, struct mtip_tx_ts_skb_node, list);

   if (!list_empty(&listptr->head)) 
   {
       *skb = tmp->skb;
       *ts_seq_num = tmp->ts_seq_num;
   }
   else 
   {
       CSMLOGERR("workq list is empty... mismatch with count\n");
       rv = -1;
   }
   return rv;
}

void mtip_process_timestamp(u32 link_index, u32 timestamp_secs, u32 timestamp_nsecs, u8 read_ts_seq_num)
{
    struct sk_buff* skb = NULL;
    struct mtip_time_stamp time_stamp = {0};

    if(link_index >= MTIP_MAX_LINKS || platform_driver_priv == NULL || platform_driver_priv->mtip_links[link_index] == NULL)
         return;

    CSMLOGDBG("process tx timestamp %d, %d, read_ts_seq_num: %d\n", timestamp_secs, timestamp_nsecs, read_ts_seq_num);

    // called directly from the MAC's PTP-TX hardirq handler (hardirq-safe body: only
    // takes ptp_lock via spin_lock_irqsave and calls non-sleeping skb_tstamp_tx()/skb_hwtstamps())
    // acquire the lock
    mtip_ptp_tx_ts_lock_acquire(link_index);
    CSMLOGPTP("hw_ts_seq_num=%d,timestamp_secs=%d, timestamp_nsecs=%d,ts_list_size=%d, \
       skb_list_size=%d[%s]\n",read_ts_seq_num,timestamp_secs, \
       timestamp_nsecs,mtip_ptp_tx_ts_list_size(link_index), \
       mtip_ptp_tx_ts_skb_list_size(link_index),__func__);
    /*
     * Identify the packet type by sequence snumber
     * if it is the ecpri MSG5 packet
     */
    time_stamp.tstamp_secs = timestamp_secs;
    time_stamp.tstamp_nsecs = timestamp_nsecs;
    CSMLOGPTP("MTIP_INTRUPT: Seq Num Packet %d\n",read_ts_seq_num);
    if(MTIP_ECPRI_MSG5 == read_ts_seq_num)
    {
	    if(!is_valid_mtip_msg5_tx_ts_skb_exist())
	    {
		    mtip_msg5_tx_ts_set(time_stamp);
	    }
	    else
	    {
		    skb = mtip_msg5_tx_ts_skb_get();
		    mtip_ptp_set_tx_timestamp(skb, timestamp_secs, timestamp_nsecs);
		    mtip_msg5_tx_ts_skb_clear();
		    //dev_kfree_skb(skb);
	    }
    }
    // check if there is an skb pending
    else
    {
      if(!mtip_is_valid_mtip_ptp_tx_ts_skb_exist(link_index, read_ts_seq_num))
      {
	platform_driver_priv->mtip_links[link_index]->tstamp_info.tstamp[read_ts_seq_num] = time_stamp;
	CSMLOGPTP("SEQ %d : SKB not found in DB, saving time stamp %s\n", read_ts_seq_num,__func__);
      }
      else
      {
	 mtip_ptp_set_tx_timestamp(mtip_ptp_tx_ts_skb_get(link_index, read_ts_seq_num),
			 timestamp_secs,
			 timestamp_nsecs);
	 mtip_ptp_tx_ts_skb_clear(link_index, read_ts_seq_num);
	 platform_driver_priv->mtip_links[link_index]->tstamp_info.tstamp[read_ts_seq_num].tstamp_secs = 0;
	 platform_driver_priv->mtip_links[link_index]->tstamp_info.tstamp[read_ts_seq_num].tstamp_nsecs = 0;
	 CSMLOGPTP("SEQ %d : Got SKB  in DB, saving time stamp sec=%d nsec=%d %s\n",read_ts_seq_num,timestamp_secs, timestamp_nsecs, __func__);
      }
    }
    // release the lock
    mtip_ptp_tx_ts_lock_release(link_index);
}

void mtip_ptp_set_rx_timestamp(struct sk_buff* skb, u32 timestamp_secs, u32 timestamp_nsecs)
{
    struct skb_shared_hwtstamps *shhwtstamp = NULL;
    u64 nanosecs = ((u64)timestamp_secs)*NSEC_PER_SEC + (u64)timestamp_nsecs;

    shhwtstamp = skb_hwtstamps(skb);
    memset(shhwtstamp, 0, sizeof(struct skb_shared_hwtstamps));

    CSMLOGPTP("Read rx nanosecs %ld\n", nanosecs);

    shhwtstamp->hwtstamp = ns_to_ktime(nanosecs);
}

void mtip_ptp_set_tx_timestamp(struct sk_buff* skb, u32 timestamp_secs, u32 timestamp_nsecs)
{
    struct skb_shared_hwtstamps shhwtstamp;
    u64 nanosecs = ((u64)timestamp_secs)*NSEC_PER_SEC + (u64)timestamp_nsecs;

    CSMLOGPTP("Read tx nanosecs %ld\n", nanosecs);

    memset(&shhwtstamp, 0, sizeof(struct skb_shared_hwtstamps));
    shhwtstamp.hwtstamp = ns_to_ktime(nanosecs);
    skb_tstamp_tx(skb, &shhwtstamp);
}

