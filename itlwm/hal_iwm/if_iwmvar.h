/*
* Copyright (C) 2020  钟先耀
*
* This program is free software; you can redistribute it and/or modify
* it under the terms of the GNU General Public License as published by
* the Free Software Foundation; either version 2 of the License, or
* (at your option) any later version.
*
* This program is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
* GNU General Public License for more details.
*/
/*    $OpenBSD: if_iwmvar.h,v 1.57 2020/10/11 07:05:28 mpi Exp $    */

/*
 * Copyright (c) 2014 genua mbh <info@genua.de>
 * Copyright (c) 2014 Fixup Software Ltd.
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

/*-
 * Based on BSD-licensed source modules in the Linux iwlwifi driver,
 * which were used as the reference documentation for this implementation.
 *
 * Driver version we are currently based off of is
 * Linux 3.14.3 (tag id a2df521e42b1d9a23f620ac79dbfe8655a8391dd)
 *
 ***********************************************************************
 *
 * This file is provided under a dual BSD/GPLv2 license.  When using or
 * redistributing this file, you may do so under either license.
 *
 * GPL LICENSE SUMMARY
 *
 * Copyright(c) 2007 - 2013 Intel Corporation. All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of version 2 of the GNU General Public License as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110,
 * USA
 *
 * The full GNU General Public License is included in this distribution
 * in the file called COPYING.
 *
 * Contact Information:
 *  Intel Linux Wireless <ilw@linux.intel.com>
 * Intel Corporation, 5200 N.E. Elam Young Parkway, Hillsboro, OR 97124-6497
 *
 *
 * BSD LICENSE
 *
 * Copyright(c) 2005 - 2013 Intel Corporation. All rights reserved.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 *  * Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 *  * Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in
 *    the documentation and/or other materials provided with the
 *    distribution.
 *  * Neither the name Intel Corporation nor the names of its
 *    contributors may be used to endorse or promote products derived
 *    from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
 * A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
 * OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 * SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
 * LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

/*-
 * Copyright (c) 2007-2010 Damien Bergamini <damien.bergamini@free.fr>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#include <net80211/ieee80211_var.h>
#include <net80211/ieee80211_amrr.h>
#include <net80211/ieee80211_ra.h>
#include <net80211/ieee80211_radiotap.h>

#include <IOKit/network/IOMbufMemoryCursor.h>
#include <IOKit/IODMACommand.h>

#include "rs.h"

struct iwm_rx_radiotap_header {
    struct ieee80211_radiotap_header wr_ihdr;
    uint64_t    wr_tsft;
    uint8_t        wr_flags;
    uint8_t        wr_rate;
    uint16_t    wr_chan_freq;
    uint16_t    wr_chan_flags;
    int8_t        wr_dbm_antsignal;
    int8_t        wr_dbm_antnoise;
} __packed;

#define IWM_RX_RADIOTAP_PRESENT                        \
    ((1 << IEEE80211_RADIOTAP_TSFT) |                \
     (1 << IEEE80211_RADIOTAP_FLAGS) |                \
     (1 << IEEE80211_RADIOTAP_RATE) |                \
     (1 << IEEE80211_RADIOTAP_CHANNEL) |                \
     (1 << IEEE80211_RADIOTAP_DBM_ANTSIGNAL) |            \
     (1 << IEEE80211_RADIOTAP_DBM_ANTNOISE))

struct iwm_tx_radiotap_header {
    struct ieee80211_radiotap_header wt_ihdr;
    uint8_t        wt_flags;
    uint8_t        wt_rate;
    uint16_t    wt_chan_freq;
    uint16_t    wt_chan_flags;
} __packed;

#define IWM_TX_RADIOTAP_PRESENT                        \
    ((1 << IEEE80211_RADIOTAP_FLAGS) |                \
     (1 << IEEE80211_RADIOTAP_RATE) |                \
     (1 << IEEE80211_RADIOTAP_CHANNEL))

#define IWM_UCODE_SECT_MAX 16
#define IWM_FWDMASEGSZ (192*1024)
#define IWM_FWDMASEGSZ_8000 (320*1024)
/* sanity check value */
#define IWM_FWMAXSIZE (2*1024*1024)

/*
 * fw_status is used to determine if we've already parsed the firmware file
 *
 * In addition to the following, status < 0 ==> -error
 */
#define IWM_FW_STATUS_NONE        0
#define IWM_FW_STATUS_INPROGRESS    1
#define IWM_FW_STATUS_DONE        2

enum iwm_ucode_type {
    IWM_UCODE_TYPE_REGULAR,
    IWM_UCODE_TYPE_INIT,
    IWM_UCODE_TYPE_WOW,
    IWM_UCODE_TYPE_REGULAR_USNIFFER,
    IWM_UCODE_TYPE_MAX
};

struct iwm_fw_onesect {
    void *fws_data;
    uint32_t fws_len;
    uint32_t fws_devoff;
};

struct iwm_fw_sects {
    struct iwm_fw_onesect fw_sect[IWM_UCODE_SECT_MAX];
    size_t fw_totlen;
    int fw_count;
    uint32_t paging_mem_size;
};

struct iwm_fw_info {
    void *fw_rawdata;
    size_t fw_rawsize;
    int fw_status;

    struct iwm_fw_sects fw_sects[IWM_UCODE_TYPE_MAX];
};

struct iwm_nvm_data {
    int n_hw_addrs;
    uint8_t hw_addr[ETHER_ADDR_LEN];

    uint8_t calib_version;
    uint16_t calib_voltage;

    uint16_t raw_temperature;
    uint16_t kelvin_temperature;
    uint16_t kelvin_voltage;
    uint16_t xtal_calib[2];

    int sku_cap_band_24GHz_enable;
    int sku_cap_band_52GHz_enable;
    int sku_cap_11n_enable;
    int sku_cap_11ac_enable;
    int sku_cap_amt_enable;
    int sku_cap_ipan_enable;
    int sku_cap_mimo_disable;

    uint8_t radio_cfg_type;
    uint8_t radio_cfg_step;
    uint8_t radio_cfg_dash;
    uint8_t radio_cfg_pnum;
    uint8_t valid_tx_ant, valid_rx_ant;
    bool vht160_supported;

    uint16_t nvm_version;
    uint8_t max_tx_pwr_half_dbm;

    int lar_enabled;
};

/* max bufs per tfd the driver will use */
#define IWM_MAX_CMD_TBS_PER_TFD 2

struct iwm_host_cmd {
    const void *data[IWM_MAX_CMD_TBS_PER_TFD];
    struct iwm_rx_packet *resp_pkt;
    size_t resp_pkt_len;
    unsigned long _rx_page_addr;
    uint32_t _rx_page_order;
    int handler_status;

    uint32_t flags;
    uint16_t len[IWM_MAX_CMD_TBS_PER_TFD];
    uint8_t dataflags[IWM_MAX_CMD_TBS_PER_TFD];
    uint32_t id;
};

/*
 * DMA glue is from iwn
 */

struct iwm_dma_info {
#ifdef AIRPORT_VTD
    ItlDmaBuffer mapping;
#endif
	IOBufferMemoryDescriptor* buffer;
    bus_addr_t        paddr;
    void             *vaddr;
    size_t        size;
    IODMACommand *cmd;
};

/**
 * struct iwm_fw_paging
 * @fw_paging_block: dma memory info
 * @fw_paging_size: page size
 */
struct iwm_fw_paging {
    struct iwm_dma_info fw_paging_block;
    uint32_t fw_paging_size;
};

#define IWM_TX_RING_COUNT    256
#define IWM_TX_RING_LOMARK    192
#define IWM_TX_RING_HIMARK    224

struct iwm_tx_data {
#ifdef AIRPORT_VTD
    bool commandPending;
    bool commandWaiting;
    uint32_t commandCode;
    uint64_t commandSubmitUS;
#endif
    bus_dmamap_t    map;
    bus_addr_t    cmd_paddr;
    bus_addr_t    scratch_paddr;
    mbuf_t m;
    struct iwm_node *in;
    int txmcs;
    int txrate;
    int totlen;
    uint16_t fc;
    
    struct ieee80211_tx_info info;
};

struct iwm_tx_ring {
    struct iwm_dma_info    desc_dma;
    struct iwm_dma_info    cmd_dma;
    struct iwm_tfd        *desc;
    struct iwm_device_cmd    *cmd;
    struct iwm_tx_data    data[IWM_TX_RING_COUNT];
    int            qid;
    int            queued;
    int            cur;
    int            read;
    int            tail;
};

#define IWM_RX_MQ_RING_COUNT    512
#define IWM_RX_RING_COUNT    256
/* Linux driver optionally uses 8k buffer */
#define IWM_RBUF_SIZE        4096

struct iwm_rx_data {
    mbuf_t m;
    bus_dmamap_t    map;
};

struct iwm_rx_ring {
    struct iwm_dma_info    free_desc_dma;
    struct iwm_dma_info    stat_dma;
    struct iwm_dma_info    used_desc_dma;
    void            *desc;
    struct iwm_rb_status    *stat;
    struct iwm_rx_data    data[IWM_RX_MQ_RING_COUNT];
    int            cur;
};

#define IWM_FLAG_USE_ICT    0x01    /* using Interrupt Cause Table */
#define IWM_FLAG_RFKILL        0x02    /* radio kill switch is set */
#define IWM_FLAG_SCANNING    0x04    /* scan in progress */
#define IWM_FLAG_MAC_ACTIVE    0x08    /* MAC context added to firmware */
#define IWM_FLAG_BINDING_ACTIVE    0x10    /* MAC->PHY binding added to firmware */
#define IWM_FLAG_STA_ACTIVE    0x20    /* AP added to firmware station table */
#define IWM_FLAG_TE_ACTIVE    0x40    /* time event is scheduled */
#define IWM_FLAG_HW_ERR        0x80    /* hardware error occurred */
#define IWM_FLAG_SHUTDOWN    0x100    /* shutting down; new tasks forbidden */
#define IWM_FLAG_BGSCAN        0x200    /* background scan in progress */

struct iwm_ucode_status {
    uint32_t uc_error_event_table;
    uint32_t uc_umac_error_event_table;
    uint32_t uc_log_event_table;

    int uc_ok;
    int uc_intr;
};

#define IWM_CMD_RESP_MAX PAGE_SIZE

/* lower blocks contain EEPROM image and calibration data */
#define IWM_OTP_LOW_IMAGE_SIZE_FAMILY_7000     16384
#define IWM_OTP_LOW_IMAGE_SIZE_FAMILY_8000    32768

#define IWM_TE_SESSION_PROTECTION_MAX_TIME_MS 1000
#define IWM_TE_SESSION_PROTECTION_MIN_TIME_MS 400

enum IWM_CMD_MODE {
    IWM_CMD_ASYNC        = (1 << 0),
    IWM_CMD_WANT_RESP    = (1 << 1),
    IWM_CMD_SEND_IN_RFKILL    = (1 << 2),
};
enum iwm_hcmd_dataflag {
    IWM_HCMD_DFL_NOCOPY     = (1 << 0),
    IWM_HCMD_DFL_DUP        = (1 << 1),
};

#define IWM_NUM_PAPD_CH_GROUPS    9
#define IWM_NUM_TXP_CH_GROUPS    9

struct iwm_phy_db_entry {
    uint16_t size;
    uint8_t *data;
};

struct iwm_phy_db {
    struct iwm_phy_db_entry    cfg;
    struct iwm_phy_db_entry    calib_nch;
    struct iwm_phy_db_entry    calib_ch_group_papd[IWM_NUM_PAPD_CH_GROUPS];
    struct iwm_phy_db_entry    calib_ch_group_txp[IWM_NUM_TXP_CH_GROUPS];
};

struct iwm_phy_ctxt {
    uint16_t id;
    uint16_t color;
    uint32_t ref;
    struct ieee80211_channel *channel;
};

struct iwm_bf_data {
    int bf_enabled;        /* filtering    */
    int ba_enabled;        /* abort    */
    int ave_beacon_signal;
    int last_cqm_event;
};

/**
 * struct iwm_reorder_buffer - per ra/tid/queue reorder buffer
 * @head_sn: reorder window head sn
 * @num_stored: number of mpdus stored in the buffer
 * @buf_size: the reorder buffer size as set by the last addba request
 * @queue: queue of this reorder buffer
 * @last_amsdu: track last ASMDU SN for duplication detection
 * @last_sub_index: track ASMDU sub frame index for duplication detection
 * @reorder_timer: timer for frames are in the reorder buffer. For AMSDU
 *     it is the time of last received sub-frame
 * @removed: prevent timer re-arming
 * @valid: reordering is valid for this queue
 * @consec_oldsn_drops: consecutive drops due to old SN
 * @consec_oldsn_ampdu_gp2: A-MPDU GP2 timestamp to track
 *     when to apply old SN consecutive drop workaround
 * @consec_oldsn_prev_drop: track whether or not an MPDU
 *     that was single/part of the previous A-MPDU was
 *     dropped due to old SN
 */
struct iwm_reorder_buffer {
    uint16_t head_sn;
    uint16_t num_stored;
    uint16_t buf_size;
    uint16_t last_amsdu;
    uint8_t last_sub_index;
    CTimeout *reorder_timer;
    int removed;
    int valid;
    unsigned int consec_oldsn_drops;
    uint32_t consec_oldsn_ampdu_gp2;
    unsigned int consec_oldsn_prev_drop;
#define IWM_AMPDU_CONSEC_DROPS_DELBA   20
};

/**
 * struct iwm_reorder_buf_entry - reorder buffer entry per frame sequence
 number
 * @frames: list of mbufs stored (A-MSDU subframes share a sequence number)
 * @reorder_time: time the packet was stored in the reorder buffer
 */
struct iwm_reorder_buf_entry {
    struct mbuf_list frames;
    struct timeval reorder_time;
    uint32_t rx_pkt_status;
    int chanidx;
    int is_shortpre;
    uint32_t rate_n_flags;
    uint32_t device_timestamp;
    struct ieee80211_rxinfo rxi;
};

/**
 * struct iwm_rxba_data - BA session data
 * @sta_id: station id
 * @tid: tid of the session
 * @baid: baid of the session
 * @timeout: the timeout set in the addba request
 * @entries_per_queue: # of buffers per queue
 * @last_rx: last rx timestamp, updated only if timeout passed from last update
 * @session_timer: timer to check if BA session expired, runs at 2 * timeout
 * @sc: softc pointer, needed for timer context
 * @reorder_buf: reorder buffer
 * @reorder_buf_data: buffered frames, one entry per sequence number
 */
struct iwm_rxba_data {
    uint8_t sta_id;
    uint8_t tid;
    uint8_t baid;
    uint16_t timeout;
    uint16_t entries_per_queue;
    struct timeval last_rx;
    CTimeout *session_timer;
    struct iwm_softc *sc;
    struct iwm_reorder_buffer reorder_buf;
    struct iwm_reorder_buf_entry entries[IEEE80211_BA_MAX_WINSZ];
};

static inline struct iwm_rxba_data *
iwm_rxba_data_from_reorder_buf(struct iwm_reorder_buffer *buf)
{
    return (struct iwm_rxba_data *)((uint8_t *)buf -
                    offsetof(struct iwm_rxba_data, reorder_buf));
}

/**
 * struct iwm_rxq_dup_data - per station per rx queue data
 * @last_seq: last sequence per tid for duplicate packet detection
 * @last_sub_frame: last subframe packet
 */
struct iwm_rxq_dup_data {
    uint16_t last_seq[IWM_MAX_TID_COUNT + 1];
    uint8_t last_sub_frame[IWM_MAX_TID_COUNT + 1];
};

struct iwm_tx_ba {
   struct iwm_node *    wn;
    uint32_t rate_n_flags;
    uint8_t lq_color;
    uint16_t tx_time;
    uint32_t tx_count_last;
    uint32_t tx_count;
    unsigned long tpt_meas_start;
};

struct iwm_ba_task_data {
    uint32_t        start_tidmask;
    uint32_t        stop_tidmask;
};

struct iwm_softc {
	struct device sc_dev;
	struct ieee80211com sc_ic;
	int (*sc_newstate)(struct ieee80211com *, enum ieee80211_state, int);
	int sc_newstate_pending;

	struct ieee80211_amrr sc_amrr;
	CTimeout *sc_calib_to;
	CTimeout *sc_led_blink_to;
    pci_intr_handle_t ih;

	struct task		init_task; /* NB: not reference-counted */
//	struct refcnt		task_refs;
	struct task		newstate_task;
	enum ieee80211_state	ns_nstate;
	int			ns_arg;

	/* Task for firmware BlockAck setup/teardown and its arguments. */
	struct task		ba_task;
	struct iwm_ba_task_data    ba_rx;
    struct iwm_ba_task_data    ba_tx;

    /* Task for ERP/HT prot/slot-time/EDCA updates. */
    struct task		mac_ctxt_task;
    struct task     chan_ctxt_task;

	bus_space_tag_t sc_st;
	bus_space_handle_t sc_sh;
	bus_size_t sc_sz;
	bus_dma_tag_t sc_dmat;
	pci_chipset_tag_t sc_pct;
	pcitag_t sc_pcitag;
	IOInterruptEventSource *sc_ih;
    int sc_msix;

	/* TX scheduler rings. */
	struct iwm_dma_info		sched_dma;
	uint32_t			sched_base;

	/* TX/RX rings. */
	struct iwm_tx_ring txq[IWM_MAX_QUEUES];
	struct iwm_rx_ring rxq;
	int qfullmsk;
    int cmdqid;
    
    uint8_t sc_mgmt_last_antenna_idx;
    uint8_t sc_tx_ant;

	int sc_sf_state;

	/* ICT table. */
	struct iwm_dma_info	ict_dma;
	int			ict_cur;

	int sc_hw_rev;
#define IWM_SILICON_A_STEP	0
#define IWM_SILICON_B_STEP	1
#define IWM_SILICON_C_STEP	2
#define IWM_SILICON_D_STEP	3
	int sc_hw_id;
	int sc_device_family;
#define IWM_DEVICE_FAMILY_7000	1
#define IWM_DEVICE_FAMILY_8000	2
#define IWM_DEVICE_FAMILY_9000  3

	struct iwm_dma_info kw_dma;
	struct iwm_dma_info fw_dma;

	int sc_fw_chunk_done;
	int sc_init_complete;
#define IWM_INIT_COMPLETE	0x01
#define IWM_CALIB_COMPLETE	0x02

	struct iwm_ucode_status sc_uc;
	enum iwm_ucode_type sc_uc_current;
	char sc_fwver[32];

	int sc_capaflags;
	int sc_capa_max_probe_len;
	int sc_capa_n_scan_channels;
	uint8_t sc_ucode_api[howmany(IWM_NUM_UCODE_TLV_API, NBBY)];
    uint8_t sc_enabled_capa[howmany(IWM_NUM_UCODE_TLV_CAPA, NBBY)];
#define IWM_MAX_FW_CMD_VERSIONS    64
    struct iwm_fw_cmd_version cmd_versions[IWM_MAX_FW_CMD_VERSIONS];
    int n_cmd_versions;
	char sc_fw_mcc[3];
    uint16_t sc_fw_mcc_int;

    /* LAR: the firmware's notice, answered from mcc_task (it sleeps on a command). */
    struct task mcc_task;
    uint16_t sc_mcc_notif_mcc;
    uint8_t sc_mcc_notif_src;
    /* The last MCC_UPDATE reply applied to ic_channels in this firmware run. */
    int sc_lar_applied;
    uint16_t sc_lar_mcc;
    uint8_t sc_lar_src;
    uint32_t sc_lar_status;
    /* Raw NVM/MCC flags of the map last applied, by channel number; 0 = not valid. */
    uint16_t sc_reg_chflags[IEEE80211_CHAN_MAX + 1];
    /* Country element of the associated AP's beacons, and which BSSID it came from. */
    int sc_ap_cc_valid;
    uint8_t sc_ap_cc[2];
    uint8_t sc_ap_cc_bssid[IEEE80211_ADDR_LEN];
    /* v45 band beacon hint: last U-NII-3 beacon with a Country IE (any AP). */
    uint64_t sc_lar_hint_us;
    uint8_t sc_lar_hint_cc[2];
    uint8_t sc_lar_hint_ch;
    uint8_t sc_lar_hint_bssid[IEEE80211_ADDR_LEN];
    /* Last AWDL gate verdicts logged for 6, 44, 149, so dmesg shows only changes. */
    uint32_t sc_lar_logged[3];
    int sc_lar_logged_valid;
    /* Counters published to the IORegistry root as ITLIwmLar* (iwm_lar_publish). */
    uint32_t sc_lar_requests, sc_lar_notices, sc_lar_skipped;
    int sc_lar_last_err;

    /* Firmware asserts, captured in the interrupt from the error tables (ITLIwmFw*). */
    uint32_t sc_fw_errors;
    uint32_t sc_fw_err_id, sc_fw_err_blink2, sc_fw_err_ilink1, sc_fw_err_ilink2;
    uint32_t sc_fw_err_data1, sc_fw_err_hcmd;
    uint32_t sc_fw_umac_err_id, sc_fw_umac_blink1, sc_fw_umac_blink2, sc_fw_umac_cmd;
    uint32_t sc_host_last_cmd;          /* last command id the driver sent */
    int sc_fw_err_awdl;                 /* the error hit while a listener stage was active */
    int sc_fw_err_publish;              /* captured, not yet published */

    /* Stage 3a: the AWDL listener MAC context (-iwmawdlmac). */
    struct task awdl_task;              /* on sc_nswq, serialized with newstate_task */
    IOLock *sc_awdl_lock;               /* add/remove vs. chan_ctxt_task (systq) */
    int sc_awdl_enabled;
    int sc_awdl_latched;
    const char *sc_awdl_latch_reason;
    int sc_awdl_held;
    int sc_awdl_active;                 /* MAC added and in the station's binding */
    int sc_awdl_generation;             /* sc_generation when it was added */
    unsigned sc_awdl_channel;
    int sc_awdl_last_err;
    const char *sc_awdl_last_op;
    uint32_t sc_awdl_skip;              /* IwmAwdl::kSkip* of the last evaluation */
    uint32_t sc_awdl_adds, sc_awdl_removes;
    /* Read-only RX count of Apple AWDL action frames (ITLIwmAwdlRxFrames). */
    uint32_t sc_awdl_rx_frames;
    unsigned sc_awdl_rx_last_channel;
    int sc_awdl_rx_last_rssi;

    /* Stage 3b (-iwmawdlsta): station 2 on queue 2. 3c (-iwmawdltx): macOS's sync frames at OFDM 6M. */
    int sc_awdl_sta_enabled, sc_awdl_tx_enabled, sc_awdl_rx_forward;
    int sc_awdl_sta_active;
    int sc_awdl_tx_override;            /* set around iwm_tx() for one listener frame */
    uint8_t sc_awdl_addr[IEEE80211_ADDR_LEN];   /* macOS's AWDL address, once a built frame shows it */
    int sc_awdl_addr_known;
    CTimeout *sc_awdl_tx_to;
    struct task awdl_tx_task;           /* on sc_nswq */
    uint32_t sc_awdl_tx_built, sc_awdl_tx_notready, sc_awdl_tx_sent, sc_awdl_tx_err;
    uint32_t sc_awdl_tx_ok, sc_awdl_tx_fail, sc_awdl_tx_noroom, sc_awdl_addr_changes;
    uint32_t sc_awdl_rx_forwarded, sc_awdl_rx_refused;
    uint8_t sc_awdl_tx_ant;
    uint8_t sc_awdl_tx_two_ant;         /* both TX antennas valid and BT-free for 2x2 MIMO */
    uint8_t sc_awdl_tx_rate_step;       /* IwmAwdl::unicastRateNFlags() adaptive step */
    uint32_t sc_awdl_tx_rate_win_ok, sc_awdl_tx_rate_win_fail;
    uint32_t sc_awdl_tx_rate_ups, sc_awdl_tx_rate_downs;
    /* Data path and two-channel mode (-iwmawdlmulti): PHY 1 + own binding + TIME_QUOTA split. */
    int sc_awdl_multi_enabled;
    int sc_awdl_multi;                  /* listener on PHY 1 with its own binding (quota includes it) */
    unsigned sc_awdl_want_ch;           /* placement chosen for the next add */
    int sc_awdl_want_multi;
    uint64_t sc_awdl_last_sync_us;
    uint32_t sc_awdl_data_rx, sc_awdl_data_rx_bad, sc_awdl_data_tx, sc_awdl_data_tx_err;
    uint32_t sc_awdl_rx_kept_awdl, sc_awdl_rx_kept_other;   /* frames kept from net80211 (IwmAwdl::stationRx) */
    uint32_t sc_awdl_en0_lan;           /* en0 data frames to/from LAN peers (IwmAwdl::en0LanPeerFrame) */
    uint32_t sc_awdl_quota_sends, sc_awdl_quota_err, sc_awdl_phy_err;
    int sc_awdl_quota_boost;            /* IwmAwdl::QuotaLevel: 0=idle (64/64), 1=peer (88/40), 2=active (104/24) */
    uint32_t sc_awdl_quota_boosts;
    uint64_t sc_awdl_quota_retry_us;    /* earliest uptime to retry TIME_QUOTA boost after ENOSPC or a lost reply */
    unsigned sc_awdl_quota_lost_row;    /* TIME_QUOTA replies lost in a row; not 0: the firmware's split isn't known */
    uint32_t sc_awdl_quota_lost;        /* the same, in total */
    uint32_t sc_rx_kept_replies;        /* RX buffers walked on after a frame in them was dropped for want of memory */
    uint32_t sc_rx_dma_fail, sc_rx_bad_record, sc_rx_bad_phy, sc_rx_crc, sc_rx_overrun;
    uint32_t sc_awdl_rx_off_channel, sc_awdl_ba_busy;
    uint64_t sc_awdl_last_peer_rx_us;   /* last valid peer AWDL action frame on our channel */
    uint64_t sc_awdl_last_publish_us;
    unsigned sc_awdl_width;             /* active listener PHY width in MHz (20/40/80) */
    uint32_t sc_awdl_rx_rate[6];        /* IwmAwdl::RxRateBucket counts for AWDL data RX */
    /* Diagnostics: queue-2 frame kind per ring slot (IwmAwdl::FrameKind), completions per kind. */
    uint8_t sc_awdl_slot_kind[IWM_TX_RING_COUNT];
    uint8_t sc_awdl_slot_peer[IWM_TX_RING_COUNT][IEEE80211_ADDR_LEN];
    uint64_t sc_awdl_slot_tx_us[IWM_TX_RING_COUNT];
    uint32_t sc_awdl_d_sync_ok, sc_awdl_d_sync_fail;
    uint32_t sc_awdl_d_uc_ok, sc_awdl_d_uc_noack, sc_awdl_d_uc_otherfail;
    uint32_t sc_awdl_d_uc_retried, sc_awdl_d_uc_retry_sum, sc_awdl_d_uc_bt_kills;
    uint64_t sc_awdl_d_uc_air_us, sc_awdl_d_uc_flight_us;
    uint32_t sc_awdl_d_uc_air_max_us, sc_awdl_d_uc_flight_max_us;
    uint32_t sc_awdl_d_gr_ok, sc_awdl_d_gr_fail, sc_awdl_d_other_ok, sc_awdl_d_other_fail;
    uint32_t sc_awdl_d_last_uc_fail_status;
    uint8_t sc_awdl_d_last_uc_dst[2];
    uint64_t sc_awdl_d_last_uc_tx_us, sc_awdl_d_last_uc_ack_us;
    uint32_t sc_awdl_d_rx_uc_us, sc_awdl_d_rx_uc_other, sc_awdl_d_rx_group;
    uint32_t sc_awdl_d_rx_retry, sc_awdl_d_rx_dup, sc_awdl_d_rx_addba, sc_awdl_d_tx_addba_decl;
    uint32_t sc_awdl_bgscan_deferred;
    /* Stage 4: hardware RX Block Ack on kPeerStaId (3) with promiscuous filter off while active. */
    int sc_awdl_ba_peer_added, sc_awdl_ba_filter_off, sc_awdl_ba_failed_gen;
    uint8_t sc_awdl_ba_peer[IEEE80211_ADDR_LEN];
    uint8_t sc_awdl_ba_tids, sc_awdl_ba_tid_teardown, sc_awdl_ba_tid_token[8];
    uint16_t sc_awdl_ba_seq;
    uint64_t sc_awdl_ba_last_us;
    uint32_t sc_awdl_ba_sessions, sc_awdl_ba_answers, sc_awdl_ba_delbas, sc_awdl_ba_status;
    /* v56: where each session starts, for IwmAwdl::RxOrder. Written before the TID's bit in sc_awdl_ba_tids. */
    int sc_awdl_order_enabled;
    int sc_awdl_bulk_quota_enabled;
    uint32_t sc_awdl_order_wait_us;
    uint16_t sc_awdl_ba_tid_ssn[8], sc_awdl_ba_tid_window[8];
    uint8_t sc_awdl_ba_tid_session[8];
    CTimeout *sc_awdl_order_to;
    uint64_t sc_awdl_d_last_rx_us;
    uint32_t sc_awdl_cmd_retries;
    /* Command-ring leak/recovery telemetry (ITLIwmCmdRing). */
    uint32_t sc_cmd_unhandled_resp, sc_cmd_unhandled_code;
    uint8_t sc_cmd_unhandled_flags;
    uint32_t sc_cmd_reclaimed, sc_cmd_reclaimed_code;
    int sc_cmd_reclaimed_idx;
    uint32_t sc_cmd_timeouts, sc_cmd_timeout_code;
    /* -itlawdlsvcmerge on iwm: the peer's service records merged into frames for awdl0, as iwx. */
    int sc_awdl_svcmerge;
    uint32_t sc_awdl_svc_merged, sc_awdl_svc_records, sc_awdl_svc_refused, sc_awdl_svc_last_err;
    /* Peer action-frame diagnostics: subtypes, TLV 6/2 presence, distinct senders (last 2 bytes). */
    uint32_t sc_awdl_p_psf, sc_awdl_p_mif, sc_awdl_p_other, sc_awdl_p_bad, sc_awdl_p_tlv6, sc_awdl_p_tlv2;
    uint32_t sc_awdl_p_own;
    uint8_t sc_awdl_p_version;
    uint16_t sc_awdl_p_peers[16];
    uint32_t sc_awdl_p_peer_frames[16], sc_awdl_p_peer_tlv2[16];
    unsigned sc_awdl_p_npeers;
    uint32_t sc_awdl_p_peer_rej[16];
    /* Action frames awdl0's parser (ItlAWDL::parseAction) would refuse; no longer forwarded. */
    uint32_t sc_awdl_rej_notawdl, sc_awdl_rej_unsupported, sc_awdl_rej_malformed;
    uint32_t sc_awdl_zero_pad_trimmed, sc_awdl_rej_tail;
    uint16_t sc_awdl_rej_len;
    uint8_t sc_awdl_rej_version, sc_awdl_rej_subtype, sc_awdl_rej_flags;
    uint64_t sc_awdl_last_data_us;      /* last AWDL data sent or received (sync pacing) */
    uint64_t sc_awdl_last_uc_us;        /* v49: last unicast AWDL data sent to / received from a peer (quota) */
    uint64_t sc_awdl_last_mc_us;        /* v54: last multicast AWDL data sent: macOS is searching (IwmAwdl::searching) */
    uint64_t sc_awdl_contact_us;        /* v54: last unicast from a peer, or to one and acknowledged */
    unsigned sc_awdl_main_ch;           /* v54: the listener's channel without a visit (iwm_awdl_place) */
    int sc_awdl_visits_enabled;         /* v54: visits to channel 6, off with -iwmawdlnovisit */
    uint32_t sc_awdl_add_retries;       /* v54: adds tried again after a busy command ring */
    /* v50 station-link guard and telemetry (ITLIwmAwdlInfra) */
    uint64_t sc_awdl_infra_miss_us;     /* last missed-beacons notification while AWDL is active */
    uint32_t sc_awdl_infra_bmiss, sc_awdl_infra_bmiss_max, sc_awdl_infra_probes, sc_awdl_infra_guards;
    uint32_t sc_awdl_infra_drops;       /* station left RUN while AWDL was active */
    int      sc_awdl_infra_drop_tier, sc_awdl_infra_drop_to;
    uint32_t sc_awdl_infra_drop_miss_ms; /* ms since the last missed-beacons report at the drop (0xffffffff: none) */
    uint64_t sc_awdl_infra_drop_us;
    uint64_t sc_awdl_last_peer_svc_us;  /* last peer TLV 2 action frame (two-channel quota boost) */
    /* -itlawdlawsync: wake for peers' Availability Windows on our channel, as iwx. */
    int sc_awdl_awsync;
    uint32_t sc_awdl_awsync_heard, sc_awdl_awsync_sent, sc_awdl_af_keepalives;
    /* iface161 send gate: hold data TX while the active peer is off-channel or dozing. */
    int sc_awdl_gate_enabled;
    uint8_t sc_awdl_tx_peer[IEEE80211_ADDR_LEN];
    int sc_awdl_tx_peer_valid;
    uint32_t sc_awdl_gate_holds, sc_awdl_gate_away, sc_awdl_gate_doze, sc_awdl_gate_forced;
    uint32_t sc_awdl_ndp_ucast;
    uint8_t sc_awdl_gate_last_pres;

	int sc_intmask;
	int sc_flags;
    
    uint32_t sc_fh_init_mask;
    uint32_t sc_hw_init_mask;
    uint32_t sc_fh_mask;
    uint32_t sc_hw_mask;

	/*
	 * So why do we need a separate stopped flag and a generation?
	 * the former protects the device from issueing commands when it's
	 * stopped (duh).  The latter protects against race from a very
	 * fast stop/unstop cycle where threads waiting for responses do
	 * not have a chance to run in between.  Notably: we want to stop
	 * the device from interrupt context when it craps out, so we
	 * don't have the luxury of waiting for quiescense.
	 */
	int sc_generation;

//	struct rwlock ioctl_rwl;

	int sc_cap_off; /* PCIe caps */

	const char *sc_fwname;
    bus_size_t sc_fwdmasegsz;
    size_t sc_nvm_max_section_size;
    struct iwm_fw_info sc_fw;
    int sc_fw_phy_config;
    struct iwm_tlv_calib_ctrl sc_default_calib[IWM_UCODE_TYPE_MAX];

	struct iwm_nvm_data sc_nvm;
	struct iwm_phy_db sc_phy_db;

	struct iwm_bf_data sc_bf;

	int sc_tx_timer[IWM_MAX_QUEUES];
	int sc_rx_ba_sessions;

	int sc_scan_last_antenna;

	int sc_fixed_ridx;

	int sc_staid;
	int sc_nodecolor;

	uint8_t *sc_cmd_resp_pkt[IWM_TX_RING_COUNT];
	size_t sc_cmd_resp_len[IWM_TX_RING_COUNT];
	int sc_nic_locks;

	struct taskq *sc_nswq;

	struct iwm_rx_phy_info sc_last_phy_info;
	int sc_ampdu_ref;
#define IWM_MAX_BAID   32
    struct iwm_rxba_data sc_rxba_data[IWM_MAX_BAID];
    
    int agg_queue_mask;
    int agg_tid_disable;
    struct iwm_tx_ba sc_tx_ba[IEEE80211_NUM_TID];

	uint32_t sc_time_event_uid;

	/* phy contexts.  we only use the first one */
	struct iwm_phy_ctxt sc_phyctxt[IWM_NUM_PHY_CTX];

	struct iwm_notif_statistics sc_stats;
	int sc_noise;

	int host_interrupt_operation_mode;
    int sc_ltr_enabled;
    enum iwm_nvm_type nvm_type;
    int support_ldpc;
    uint8_t non_shared_ant;
    
    int sc_mqrx_supported;
    int sc_integrated;
    int sc_ltr_delay;
    int sc_xtal_latency;
    int sc_low_latency_xtal;
    
    /*
     * Paging parameters - All of the parameters should be set by the
     * opmode when paging is enabled
     */
    struct iwm_fw_paging fw_paging_db[IWM_NUM_OF_FW_PAGING_BLOCKS];
    uint16_t num_of_paging_blk;
    uint16_t num_of_pages_in_last_blk;

#if NBPFILTER > 0
	caddr_t			sc_drvbpf;

	union {
		struct iwm_rx_radiotap_header th;
		uint8_t	pad[IEEE80211_RADIOTAP_HDRLEN];
	} sc_rxtapu;
#define sc_rxtap	sc_rxtapu.th
	int			sc_rxtap_len;

	union {
		struct iwm_tx_radiotap_header th;
		uint8_t	pad[IEEE80211_RADIOTAP_HDRLEN];
	} sc_txtapu;
#define sc_txtap	sc_txtapu.th
	int			sc_txtap_len;
#endif
    union {
        struct iwl_lq_sta_rs_fw rs_fw;
        struct iwl_lq_sta rs_drv;
    } lq_sta;
    int tx_protection;
};

struct iwm_node {
    struct ieee80211_node in_ni;
    struct iwm_phy_ctxt *in_phyctxt;
    uint8_t in_macaddr[ETHER_ADDR_LEN];

    uint16_t in_id;
    uint16_t in_color;

    struct ieee80211_amrr_node in_amn;
    int lq_rate_mismatch;
    uint32_t next_ampdu_id;
    
    struct iwm_rxq_dup_data dup_data;
};
#define IWM_STATION_ID 0
#define IWM_AUX_STA_ID 1
#define IWM_MONITOR_STA_ID 2

#define IWM_ICT_SIZE        4096
#define IWM_ICT_COUNT        (IWM_ICT_SIZE / sizeof (uint32_t))
#define IWM_ICT_PADDR_SHIFT    12
