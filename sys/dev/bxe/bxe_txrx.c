/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2007-2014 QLogic Corporation. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS'
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "bxe.h"

static int	bxe_isc_txd_encap(void *, if_pkt_info_t);
static void	bxe_isc_txd_flush(void *, uint16_t, qidx_t);
static int	bxe_isc_txd_credits_update(void *, uint16_t, bool);
static int	bxe_isc_rxd_available(void *, uint16_t, qidx_t, qidx_t);
static int	bxe_isc_rxd_pkt_get(void *, if_rxd_info_t);
static void	bxe_isc_rxd_refill(void *, if_rxd_update_t);
static void	bxe_isc_rxd_flush(void *, uint16_t, uint8_t, qidx_t);

struct if_txrx bxe_txrx = {
	.ift_txd_encap = bxe_isc_txd_encap,
	.ift_txd_flush = bxe_isc_txd_flush,
	.ift_txd_credits_update = bxe_isc_txd_credits_update,
	.ift_rxd_available = bxe_isc_rxd_available,
	.ift_rxd_pkt_get = bxe_isc_rxd_pkt_get,
	.ift_rxd_refill = bxe_isc_rxd_refill,
	.ift_rxd_flush = bxe_isc_rxd_flush,
	.ift_legacy_intr = bxe_intr_legacy_filter,
};

static int
bxe_chktso_window(int nsegs, bus_dma_segment_t *segs, uint16_t mss)
{
	uint32_t num_wnds, wnd_size, wnd_sum;
	int32_t frag_idx, wnd_idx;
	unsigned short lso_mss;

	wnd_sum = 0;
	wnd_size = 10;
	num_wnds = nsegs - wnd_size - 1;
	lso_mss = htole16(mss);

	/*
	 * Total header lengths Eth+IP+TCP in first FreeBSD mbuf so calculate the
	 * first window sum of data while skipping the first assuming it is the
	 * header in FreeBSD.
	 */
	for (frag_idx = 1; (frag_idx <= wnd_size); frag_idx++)
		wnd_sum += htole16(segs[frag_idx].ds_len);

	/* check the first 10 bd window size */
	if (wnd_sum < lso_mss)
		return (1);

	/* run through the windows */
	for (wnd_idx = 0; wnd_idx < num_wnds; wnd_idx++, frag_idx++) {
		/* subtract the first mbuf->m_len of the last wndw(-header) */
		wnd_sum -= htole16(segs[wnd_idx + 1].ds_len);
		/* add the next mbuf len to the len of our new window */
		wnd_sum += htole16(segs[frag_idx].ds_len);
		if (wnd_sum < lso_mss)
			return (1);
	}

	return (0);
}

static uint8_t
bxe_set_pbd_csum_e2(struct bxe_fastpath *fp, if_pkt_info_t pi,
    uint32_t *parsing_data)
{
	int l4_off;

	if (pi->ipi_csum_flags == CSUM_IP) {
		/* no L4 checksum offload needed */
		return (0);
	}

	switch (pi->ipi_etype) {
	case ETHERTYPE_IP:
	case ETHERTYPE_IPV6:
		break;
	default:
		/* We can't offload in this case... */
		return (0);
	}

	l4_off = pi->ipi_ehdrlen + pi->ipi_ip_hlen;

	*parsing_data |=
	    (((l4_off >> 1) << ETH_TX_PARSE_BD_E2_L4_HDR_START_OFFSET_W_SHIFT) &
	    ETH_TX_PARSE_BD_E2_L4_HDR_START_OFFSET_W);

	if (pi->ipi_csum_flags & (CSUM_TCP | CSUM_TSO | CSUM_TCP_IPV6)) {
		fp->eth_q_stats.tx_ofld_frames_csum_tcp++;
		/* th_off is number of 32-bit words */
		*parsing_data |= (((pi->ipi_tcp_hlen >> 2) <<
		    ETH_TX_PARSE_BD_E2_TCP_HDR_LENGTH_DW_SHIFT) &
		    ETH_TX_PARSE_BD_E2_TCP_HDR_LENGTH_DW);
		return (l4_off + pi->ipi_tcp_hlen); /* entire header length */
	} else if (pi->ipi_csum_flags & (CSUM_UDP | CSUM_UDP_IPV6)) {
		fp->eth_q_stats.tx_ofld_frames_csum_udp++;
		/* entire header length */
		return (l4_off + sizeof(struct udphdr));
	}

	return (0);
}

static int
bxe_isc_txd_encap(void *arg, if_pkt_info_t pi)
{
	struct bxe_softc *sc = arg;
	struct bxe_fastpath *fp = &sc->fp[pi->ipi_qsidx];
	bus_dma_segment_t *segs = pi->ipi_segs;
	struct eth_tx_parse_bd_e1x *pbd_e1x = NULL;
	struct eth_tx_parse_bd_e2 *pbd_e2 = NULL;
	struct eth_tx_bd *tx_data_bd;
	struct eth_tx_bd *tx_total_pkt_size_bd = NULL;
	struct eth_tx_start_bd *tx_start_bd;
	uint32_t pbd_e2_parsing_data = 0;
	uint16_t bd_prod, pkt_prod, total_pkt_size = 0;
	uint8_t mac_type = UNICAST_ADDRESS;
	uint8_t hlen = 0;
	int i, nbds, nsegs;

	nsegs = pi->ipi_nsegs;
	pkt_prod = fp->tx_pkt_prod;
	bd_prod = fp->tx_bd_prod;
	MPASS(TX_BD(bd_prod) == pi->ipi_pidx);

	/* the LSO header must fit in the start BD */
	if ((pi->ipi_csum_flags & CSUM_TSO) && __predict_false(segs[0].ds_len <
	    pi->ipi_ehdrlen + pi->ipi_ip_hlen + pi->ipi_tcp_hlen))
		return (EFBIG);

	/* make sure it fits in the packet window */
	if (__predict_false(nsegs > BXE_MAX_SEGMENTS)) {
		if (pi->ipi_csum_flags & CSUM_TSO) {
			if (bxe_chktso_window(nsegs, segs,
			    pi->ipi_tso_segsz) != 0) {
				fp->eth_q_stats.tx_window_violation_tso++;
				return (EFBIG);
			}
		} else {
			fp->eth_q_stats.tx_window_violation_std++;
			return (EFBIG);
		}
	}

	/* set flag according to packet type (UNICAST_ADDRESS is default) */
	if (pi->ipi_mflags & M_BCAST)
		mac_type = BROADCAST_ADDRESS;
	else if (pi->ipi_mflags & M_MCAST)
		mac_type = MULTICAST_ADDRESS;

	/* prepare the first transmit (start) BD for the mbuf */
	tx_start_bd = &fp->tx_chain[TX_BD(bd_prod)].start_bd;

	tx_start_bd->addr_lo = htole32(U64_LO(segs[0].ds_addr));
	tx_start_bd->addr_hi = htole32(U64_HI(segs[0].ds_addr));
	tx_start_bd->nbytes = htole16(segs[0].ds_len);
	total_pkt_size += tx_start_bd->nbytes;
	tx_start_bd->bd_flags.as_bitfield = ETH_TX_BD_FLAGS_START_BD;

	tx_start_bd->general_data = (1 << ETH_TX_START_BD_HDR_NBDS_SHIFT);

	/* all frames have at least Start BD + Parsing BD */
	nbds = nsegs + 1;
	tx_start_bd->nbd = htole16(nbds);

	if (pi->ipi_mflags & M_VLANTAG) {
		tx_start_bd->vlan_or_ethertype = htole16(pi->ipi_vtag);
		tx_start_bd->bd_flags.as_bitfield |=
		    (X_ETH_OUTBAND_VLAN << ETH_TX_BD_FLAGS_VLAN_MODE_SHIFT);
	} else {
		/* vf tx, start bd must hold the ethertype for fw to enforce it */
		if (IS_VF(sc)) {
			tx_start_bd->vlan_or_ethertype = htons(pi->ipi_etype);
		} else {
			/* used by FW for packet accounting */
			tx_start_bd->vlan_or_ethertype = htole16(pkt_prod);
		}
	}

	/*
	 * add a parsing BD from the chain. The parsing BD is always added
	 * though it is only used for TSO and chksum
	 */
	bd_prod = TX_BD_NEXT(bd_prod);

	if (pi->ipi_csum_flags) {
		if (pi->ipi_csum_flags & CSUM_IP) {
			fp->eth_q_stats.tx_ofld_frames_csum_ip++;
			tx_start_bd->bd_flags.as_bitfield |=
			    ETH_TX_BD_FLAGS_IP_CSUM;
		}

		if (pi->ipi_csum_flags & CSUM_TCP_IPV6) {
			tx_start_bd->bd_flags.as_bitfield |=
			    (ETH_TX_BD_FLAGS_IPV6 | ETH_TX_BD_FLAGS_L4_CSUM);
		} else if (pi->ipi_csum_flags & CSUM_UDP_IPV6) {
			tx_start_bd->bd_flags.as_bitfield |=
			    (ETH_TX_BD_FLAGS_IPV6 | ETH_TX_BD_FLAGS_IS_UDP |
			    ETH_TX_BD_FLAGS_L4_CSUM);
		} else if ((pi->ipi_csum_flags & CSUM_TCP) ||
		    (pi->ipi_csum_flags & CSUM_TSO)) {
			tx_start_bd->bd_flags.as_bitfield |=
			    ETH_TX_BD_FLAGS_L4_CSUM;
		} else if (pi->ipi_csum_flags & CSUM_UDP) {
			tx_start_bd->bd_flags.as_bitfield |=
			    (ETH_TX_BD_FLAGS_L4_CSUM | ETH_TX_BD_FLAGS_IS_UDP);
		}
	}

	if (!CHIP_IS_E1x(sc)) {
		pbd_e2 = &fp->tx_chain[TX_BD(bd_prod)].parse_bd_e2;
		memset(pbd_e2, 0, sizeof(struct eth_tx_parse_bd_e2));

		if (pi->ipi_csum_flags)
			hlen = bxe_set_pbd_csum_e2(fp, pi, &pbd_e2_parsing_data);

		SET_FLAG(pbd_e2_parsing_data, ETH_TX_PARSE_BD_E2_ETH_ADDR_TYPE,
		    mac_type);
	} else {
		uint16_t global_data = 0;

		/* E1x offloads are not advertised. */
		pbd_e1x = &fp->tx_chain[TX_BD(bd_prod)].parse_bd_e1x;
		memset(pbd_e1x, 0, sizeof(struct eth_tx_parse_bd_e1x));

		SET_FLAG(global_data, ETH_TX_PARSE_BD_E1X_ETH_ADDR_TYPE,
		    mac_type);
		pbd_e1x->global_data |= htole16(global_data);
	}

	/* setup the parsing BD with TSO specific info */
	if (pi->ipi_csum_flags & CSUM_TSO) {
		fp->eth_q_stats.tx_ofld_frames_lso++;
		tx_start_bd->bd_flags.as_bitfield |= ETH_TX_BD_FLAGS_SW_LSO;

		if (__predict_false(tx_start_bd->nbytes > hlen)) {
			fp->eth_q_stats.tx_ofld_frames_lso_hdr_splits++;

			/*
			 * split the first BD into header/data making the fw
			 * job easy
			 */
			nbds++;
			tx_start_bd->nbd = htole16(nbds);
			tx_start_bd->nbytes = htole16(hlen);

			bd_prod = TX_BD_NEXT(bd_prod);

			/* new transmit BD after the tx_parse_bd */
			tx_data_bd = &fp->tx_chain[TX_BD(bd_prod)].reg_bd;
			tx_data_bd->addr_hi =
			    htole32(U64_HI(segs[0].ds_addr + hlen));
			tx_data_bd->addr_lo =
			    htole32(U64_LO(segs[0].ds_addr + hlen));
			tx_data_bd->nbytes = htole16(segs[0].ds_len - hlen);
			if (tx_total_pkt_size_bd == NULL)
				tx_total_pkt_size_bd = tx_data_bd;
		}

		if (!CHIP_IS_E1x(sc)) {
			pbd_e2_parsing_data |= ((pi->ipi_tso_segsz <<
			    ETH_TX_PARSE_BD_E2_LSO_MSS_SHIFT) &
			    ETH_TX_PARSE_BD_E2_LSO_MSS);
		}
	}

	if (pbd_e2_parsing_data)
		pbd_e2->parsing_data = htole32(pbd_e2_parsing_data);

	/* prepare remaining BDs, start tx bd contains first seg/frag */
	for (i = 1; i < nsegs; i++) {
		bd_prod = TX_BD_NEXT(bd_prod);
		tx_data_bd = &fp->tx_chain[TX_BD(bd_prod)].reg_bd;
		tx_data_bd->addr_lo = htole32(U64_LO(segs[i].ds_addr));
		tx_data_bd->addr_hi = htole32(U64_HI(segs[i].ds_addr));
		tx_data_bd->nbytes = htole16(segs[i].ds_len);
		if (tx_total_pkt_size_bd == NULL)
			tx_total_pkt_size_bd = tx_data_bd;
		total_pkt_size += tx_data_bd->nbytes;
	}

	if (tx_total_pkt_size_bd != NULL)
		tx_total_pkt_size_bd->total_pkt_bytes = total_pkt_size;

	/* update TX BD producer index value for next TX */
	bd_prod = TX_BD_NEXT(bd_prod);

	/*
	 * If the chain of tx_bd's describing this frame is adjacent to or spans
	 * an eth_tx_next_bd element then we need to increment the nbds value.
	 */
	if (TX_BD_IDX(bd_prod) < nbds)
		nbds++;

	/* don't allow reordering of writes for nbd and packets */
	mb();

	fp->tx_db.data.prod += nbds;

	fp->tx_pkt_bd_end[TX_BD(pkt_prod)] = bd_prod;
	fp->tx_pkt_prod = pkt_prod + 1;
	fp->tx_bd_prod = bd_prod;

	fp->eth_q_stats.tx_pkts++;

	pi->ipi_new_pidx = TX_BD(bd_prod);

	return (0);
}

static void
bxe_isc_txd_flush(void *arg, uint16_t qid, qidx_t pidx __unused)
{
	struct bxe_softc *sc = arg;
	struct bxe_fastpath *fp = &sc->fp[qid];

	/* recovery unloads the chip before iflib resets */
	if (__predict_false(sc->state != BXE_STATE_OPEN))
		return;

	DOORBELL(sc, fp->index, fp->tx_db.raw);

	/* Prevent speculative reads from getting ahead of the status block. */
	bus_space_barrier(sc->bar[BAR0].tag, sc->bar[BAR0].handle,
	    0, 0, BUS_SPACE_BARRIER_READ);

	/* Prevent speculative reads from getting ahead of the doorbell. */
	bus_space_barrier(sc->bar[BAR2].tag, sc->bar[BAR2].handle,
	    0, 0, BUS_SPACE_BARRIER_READ);
}

static int
bxe_isc_txd_credits_update(void *arg, uint16_t qid, bool clear)
{
	struct bxe_softc *sc = arg;
	struct bxe_fastpath *fp = &sc->fp[qid];
	uint16_t bd_end, hw_cons;
	int credits;

	mb(); /* status block fields can change */
	hw_cons = le16toh(*fp->tx_cons_sb);

	if (!clear)
		return (hw_cons != fp->tx_pkt_cons);

	credits = 0;
	while (fp->tx_pkt_cons != hw_cons) {
		bd_end = fp->tx_pkt_bd_end[TX_BD(fp->tx_pkt_cons)];
		credits += (uint16_t)(bd_end - fp->tx_bd_cons);
		fp->tx_bd_cons = bd_end;
		fp->tx_pkt_cons++;
	}

	return (credits);
}

/* CQEs carrying a frame for the stack */
static bool
bxe_rx_cqe_deliverable(union eth_rx_cqe *cqe)
{
	uint8_t cqe_fp_type;

	cqe_fp_type = cqe->fast_path_cqe.type_error_flags &
	    ETH_FAST_PATH_RX_CQE_TYPE;
	return (CQE_TYPE_FAST(cqe_fp_type) || CQE_TYPE_STOP(cqe_fp_type));
}

static uint16_t
bxe_rx_hw_cq_cons(struct bxe_fastpath *fp)
{
	uint16_t hw_cq_cons;

	mb(); /* status block fields can change */
	hw_cq_cons = le16toh(*fp->rx_cq_cons_sb);
	if ((hw_cq_cons & RCQ_USABLE_PER_PAGE) == RCQ_USABLE_PER_PAGE)
		hw_cq_cons++;
	rmb();
	return (hw_cq_cons);
}

/* iflib zeroes the rings after init: link each page as it fills */
static uint16_t
bxe_rx_bd_next(struct bxe_fastpath *fp, uint16_t bd_prod)
{
	struct eth_rx_bd *rx_bd;
	bus_addr_t busaddr;
	int page;

	if ((bd_prod & RX_BD_PER_PAGE_MASK) == (RX_BD_USABLE_PER_PAGE - 1)) {
		page = RX_BD(bd_prod) / RX_BD_TOTAL_PER_PAGE;
		rx_bd = &fp->rx_chain[(page + 1) * RX_BD_TOTAL_PER_PAGE - 2];
		busaddr = fp->rx_dma.paddr +
		    BCM_PAGE_SIZE * ((page + 1) % RX_BD_NUM_PAGES);
		rx_bd->addr_hi = htole32(U64_HI(busaddr));
		rx_bd->addr_lo = htole32(U64_LO(busaddr));
	}

	return (RX_BD_NEXT(bd_prod));
}

static uint16_t
bxe_rx_sge_next(struct bxe_fastpath *fp, uint16_t sge_prod)
{
	struct eth_rx_sge *rx_sge;
	bus_addr_t busaddr;
	int page;

	if ((sge_prod & RX_SGE_PER_PAGE_MASK) ==
	    (RX_SGE_USABLE_PER_PAGE - 1)) {
		page = RX_SGE(sge_prod) / RX_SGE_TOTAL_PER_PAGE;
		rx_sge =
		    &fp->rx_sge_chain[(page + 1) * RX_SGE_TOTAL_PER_PAGE - 2];
		busaddr = fp->rx_sge_dma.paddr +
		    BCM_PAGE_SIZE * ((page + 1) % RX_SGE_NUM_PAGES);
		rx_sge->addr_hi = htole32(U64_HI(busaddr));
		rx_sge->addr_lo = htole32(U64_LO(busaddr));
	}

	return (RX_SGE_NEXT(sge_prod));
}

/* Append the SGE pages holding len bytes; false if the list is too short. */
static bool
bxe_rx_sge_frags(struct bxe_fastpath *fp, if_rxd_info_t ri, uint16_t *sgl,
    uint32_t len)
{
	if_rxd_frag_t frag;
	uint16_t sge;
	int j, pages;

	pages = SGE_PAGE_ALIGN(len) >> SGE_PAGE_SHIFT;

	for (j = 0; j < min(pages, U_ETH_SGL_SIZE); j++) {
		sge = RX_SGE(le16toh(sgl[j]));
		fp->rx_sge_held[sge] = 0;
		frag = &ri->iri_frags[ri->iri_nfrags++];
		frag->irf_flid = 1;
		frag->irf_idx = fp->rx_sge_fl_idx[sge];
		frag->irf_len = min(len, SGE_PAGE_SIZE);
		len -= frag->irf_len;
	}

	return (pages <= U_ETH_SGL_SIZE);
}

/* TPA returns pages out of order: wait at a slot still held */
static void
bxe_rx_sge_post(struct bxe_fastpath *fp)
{
	struct eth_rx_sge *rx_sge;
	uint16_t pos, sge_prod;
	int i;

	sge_prod = fp->rx_sge_prod;
	while (fp->rx_sge_pend_cnt > 0) {
		pos = RX_SGE(sge_prod);
		if (fp->rx_sge_held[pos])
			break;
		i = fp->rx_sge_pend_head;
		rx_sge = &fp->rx_sge_chain[pos];
		rx_sge->addr_hi = htole32(U64_HI(fp->rx_sge_pend_paddr[i]));
		rx_sge->addr_lo = htole32(U64_LO(fp->rx_sge_pend_paddr[i]));
		fp->rx_sge_fl_idx[pos] = fp->rx_sge_pend_idx[i];
		fp->rx_sge_held[pos] = 1;
		fp->rx_sge_pend_head = (i + 1) % BXE_IFLIB_RX_BUFS;
		fp->rx_sge_pend_cnt--;
		sge_prod = bxe_rx_sge_next(fp, sge_prod);
	}
	fp->rx_sge_prod = sge_prod;
}

/* Returns a head BD the aggregation state cannot keep, or QIDX_INVALID. */
static qidx_t
bxe_rx_tpa_start(struct bxe_softc *sc, struct bxe_fastpath *fp,
    struct eth_fast_path_rx_cqe *cqe_fp, uint16_t bd_cons)
{
	struct bxe_rx_tpa *tpa;
	qidx_t lost = QIDX_INVALID;
	uint8_t queue = cqe_fp->queue_index;

	if (__predict_false(queue >= MAX_AGG_QS(sc))) {
		BLOGE(sc, "fp[%02d] invalid aggregation queue %d\n",
		    fp->index, queue);
		return (fp->rx_bd_fl_idx[RX_BD(bd_cons)]);
	}

	tpa = &fp->rx_tpa[queue];
	if (__predict_false(tpa->active)) {
		BLOGE(sc, "fp[%02d] TPA start on active queue %d\n",
		    fp->index, queue);
		lost = tpa->fl_idx;
	}
	tpa->fl_idx = fp->rx_bd_fl_idx[RX_BD(bd_cons)];
	tpa->placement_offset = cqe_fp->placement_offset;
	tpa->parsing_flags = le16toh(cqe_fp->pars_flags.flags);
	tpa->vlan_tag = le16toh(cqe_fp->vlan_tag);
	tpa->len_on_bd = le16toh(cqe_fp->len_on_bd);
	tpa->active = 1;

	return (lost);
}

static int
bxe_rx_tpa_stop(struct bxe_softc *sc, struct bxe_fastpath *fp,
    struct eth_end_agg_rx_cqe *cqe, if_rxd_info_t ri)
{
	struct bxe_rx_tpa *tpa;
	uint16_t pkt_len;
	uint8_t queue = cqe->queue_index;
	int i;

	if (__predict_false(queue >= MAX_AGG_QS(sc) ||
	    !fp->rx_tpa[queue].active)) {
		BLOGE(sc, "fp[%02d] TPA stop on idle queue %d\n", fp->index,
		    queue);
		return (EBADMSG);
	}

	tpa = &fp->rx_tpa[queue];
	tpa->active = 0;
	pkt_len = le16toh(cqe->pkt_len);

	ri->iri_frags[0].irf_flid = 0;
	ri->iri_frags[0].irf_idx = tpa->fl_idx;
	ri->iri_frags[0].irf_len = min(pkt_len, tpa->len_on_bd);
	ri->iri_nfrags = 1;
	ri->iri_pad = tpa->placement_offset;
	ri->iri_len = tpa->placement_offset + pkt_len;

	if (pkt_len > tpa->len_on_bd && !bxe_rx_sge_frags(fp, ri,
	    cqe->sgl_or_raw_data.sgl, pkt_len - tpa->len_on_bd)) {
		fp->eth_q_stats.rx_soft_errors++;
		for (i = 0; i < ri->iri_nfrags; i++)
			ri->iri_frags[i].irf_len = 0;
		return (0);
	}

	/* mark the checksums valid (taken care of by the firmware) */
	fp->eth_q_stats.rx_ofld_frames_csum_ip++;
	fp->eth_q_stats.rx_ofld_frames_csum_tcp_udp++;
	ri->iri_csum_data = 0xffff;
	ri->iri_csum_flags = (CSUM_IP_CHECKED | CSUM_IP_VALID |
	    CSUM_DATA_VALID | CSUM_PSEUDO_HDR);

	if (tpa->parsing_flags & PARSING_FLAGS_INNER_VLAN_EXIST) {
		ri->iri_vtag = tpa->vlan_tag;
		ri->iri_flags |= M_VLANTAG;
	}

	/* specify what RSS queue was used for this flow */
	ri->iri_flowid = fp->index;
	ri->iri_rsstype = M_HASHTYPE_OPAQUE;

	fp->eth_q_stats.rx_tpa_pkts++;

	return (0);
}

static int
bxe_isc_rxd_available(void *arg, uint16_t qid, qidx_t cidx __unused,
    qidx_t budget)
{
	struct bxe_softc *sc = arg;
	struct bxe_fastpath *fp = &sc->fp[qid];
	uint16_t cq_cons, hw_cq_cons;
	int avail;

	hw_cq_cons = bxe_rx_hw_cq_cons(fp);

	avail = 0;
	for (cq_cons = fp->rx_cq_cons; cq_cons != hw_cq_cons && avail < budget;
	    cq_cons = RCQ_NEXT(cq_cons)) {
		if (bxe_rx_cqe_deliverable(&fp->rcq_chain[RCQ(cq_cons)]))
			avail++;
	}

	return (avail);
}

static int
bxe_isc_rxd_pkt_get(void *arg, if_rxd_info_t ri)
{
	struct bxe_softc *sc = arg;
	struct bxe_fastpath *fp = &sc->fp[ri->iri_qsidx];
	if_t ifp = ri->iri_ifp;
	union eth_rx_cqe *cqe;
	struct eth_fast_path_rx_cqe *cqe_fp;
	uint16_t bd_cons, cq_cons, hw_cq_cons, len, len_on_bd;
	uint8_t cqe_fp_flags, cqe_fp_type, pad;
	qidx_t lost;
	bool drop;
	int i;

	hw_cq_cons = bxe_rx_hw_cq_cons(fp);
	bd_cons = fp->rx_bd_cons;
	cq_cons = fp->rx_cq_cons;

	for (;;) {
		if (__predict_false(cq_cons == hw_cq_cons)) {
			BLOGE(sc, "fp[%02d] no frame at RCQ %u\n",
			    fp->index, cq_cons);
			fp->rx_bd_cons = bd_cons;
			fp->rx_cq_cons = cq_cons;
			return (EIO);
		}

		cqe = &fp->rcq_chain[RCQ(cq_cons)];
		cqe_fp = &cqe->fast_path_cqe;
		cqe_fp_flags = cqe_fp->type_error_flags;
		cqe_fp_type = cqe_fp_flags & ETH_FAST_PATH_RX_CQE_TYPE;

		cq_cons = RCQ_NEXT(cq_cons);
		fp->rx_cq_prod = RCQ_NEXT(fp->rx_cq_prod);

		if (bxe_rx_cqe_deliverable(cqe))
			break;

		/* is this a slowpath msg? */
		if (CQE_TYPE_SLOW(cqe_fp_type)) {
			bxe_sp_event(sc, fp, cqe);
			continue;
		}

		/* the head BD stays with the aggregation until it stops */
		if (CQE_TYPE_START(cqe_fp_type)) {
			lost = bxe_rx_tpa_start(sc, fp, cqe_fp, bd_cons);
			bd_cons = RX_BD_NEXT(bd_cons);
			if (__predict_true(lost == QIDX_INVALID))
				continue;

			/* drop the head BD as an empty frame */
			fp->eth_q_stats.rx_soft_errors++;
			ri->iri_frags[0].irf_flid = 0;
			ri->iri_frags[0].irf_idx = lost;
			ri->iri_frags[0].irf_len = 0;
			ri->iri_nfrags = 1;
			ri->iri_len = 1;
			goto done;
		}
	}

	if (CQE_TYPE_STOP(cqe_fp_type)) {
		fp->rx_bd_cons = bd_cons;
		fp->rx_cq_cons = cq_cons;
		ri->iri_cidx = RCQ(cq_cons);
		return (bxe_rx_tpa_stop(sc, fp, &cqe->end_agg_cqe, ri));
	}

	len = le16toh(cqe_fp->pkt_len_or_gro_seg_len);
	len_on_bd = le16toh(cqe_fp->len_on_bd);
	pad = cqe_fp->placement_offset;

	ri->iri_frags[0].irf_flid = 0;
	ri->iri_frags[0].irf_idx = fp->rx_bd_fl_idx[RX_BD(bd_cons)];
	ri->iri_frags[0].irf_len = min(len, len_on_bd);
	ri->iri_nfrags = 1;
	ri->iri_pad = pad;
	ri->iri_len = pad + len;

	bd_cons = RX_BD_NEXT(bd_cons);

	drop = false;
	if (len > len_on_bd) {
		if (bxe_rx_sge_frags(fp, ri, cqe_fp->sgl_or_raw_data.sgl,
		    len - len_on_bd)) {
			fp->eth_q_stats.rx_jumbo_sge_pkts++;
		} else {
			fp->eth_q_stats.rx_erroneous_jumbo_sge_pkts++;
			drop = true;
		}
	}

	/* is this an error packet? */
	if (__predict_false(cqe_fp_flags &
	    ETH_FAST_PATH_RX_CQE_PHY_DECODE_ERR_FLG)) {
		BLOGE(sc, "flags 0x%x rx packet %u\n", cqe_fp_flags, cq_cons);
		fp->eth_q_stats.rx_soft_errors++;
		drop = true;
	}

	/* iflib frees the frame and reuses its buffers */
	if (__predict_false(drop)) {
		for (i = 0; i < ri->iri_nfrags; i++)
			ri->iri_frags[i].irf_len = 0;
		goto done;
	}

	/* validate checksum if offload enabled */
	if (if_getcapenable(ifp) & IFCAP_RXCSUM) {
		/* check for a valid IP frame */
		if (!(cqe_fp->status_flags &
		    ETH_FAST_PATH_RX_CQE_IP_XSUM_NO_VALIDATION_FLG)) {
			ri->iri_csum_flags |= CSUM_IP_CHECKED;
			if (__predict_false(cqe_fp_flags &
			    ETH_FAST_PATH_RX_CQE_IP_BAD_XSUM_FLG)) {
				fp->eth_q_stats.rx_hw_csum_errors++;
			} else {
				fp->eth_q_stats.rx_ofld_frames_csum_ip++;
				ri->iri_csum_flags |= CSUM_IP_VALID;
			}
		}

		/* check for a valid TCP/UDP frame */
		if (!(cqe_fp->status_flags &
		    ETH_FAST_PATH_RX_CQE_L4_XSUM_NO_VALIDATION_FLG)) {
			if (__predict_false(cqe_fp_flags &
			    ETH_FAST_PATH_RX_CQE_L4_BAD_XSUM_FLG)) {
				fp->eth_q_stats.rx_hw_csum_errors++;
			} else {
				fp->eth_q_stats.rx_ofld_frames_csum_tcp_udp++;
				ri->iri_csum_data = 0xFFFF;
				ri->iri_csum_flags |=
				    (CSUM_DATA_VALID | CSUM_PSEUDO_HDR);
			}
		}
	}

	/* if there is a VLAN tag then flag that info */
	if (cqe_fp->pars_flags.flags & PARSING_FLAGS_INNER_VLAN_EXIST) {
		ri->iri_vtag = cqe_fp->vlan_tag;
		ri->iri_flags |= M_VLANTAG;
	}

	/* specify what RSS queue was used for this flow */
	ri->iri_flowid = fp->index;
	ri->iri_rsstype = M_HASHTYPE_OPAQUE;

	fp->eth_q_stats.rx_pkts++;

done:
	fp->rx_bd_cons = bd_cons;
	fp->rx_cq_cons = cq_cons;
	ri->iri_cidx = RCQ(cq_cons);

	return (0);
}

static void
bxe_isc_rxd_refill(void *arg, if_rxd_update_t iru)
{
	struct bxe_softc *sc = arg;
	struct bxe_fastpath *fp = &sc->fp[iru->iru_qsidx];
	struct eth_rx_bd *rx_bd;
	uint16_t bd_prod;
	int i, j;

	if (iru->iru_flidx == 1) {
		for (i = 0; i < iru->iru_count; i++) {
			MPASS(fp->rx_sge_pend_cnt < BXE_IFLIB_RX_BUFS);
			j = (fp->rx_sge_pend_head + fp->rx_sge_pend_cnt) %
			    BXE_IFLIB_RX_BUFS;
			fp->rx_sge_pend_paddr[j] = iru->iru_paddrs[i];
			fp->rx_sge_pend_idx[j] = iru->iru_idxs[i];
			fp->rx_sge_pend_cnt++;
		}
		bxe_rx_sge_post(fp);
		return;
	}

	bd_prod = fp->rx_bd_prod;
	for (i = 0; i < iru->iru_count; i++) {
		rx_bd = &fp->rx_chain[RX_BD(bd_prod)];
		rx_bd->addr_hi = htole32(U64_HI(iru->iru_paddrs[i]));
		rx_bd->addr_lo = htole32(U64_LO(iru->iru_paddrs[i]));
		fp->rx_bd_fl_idx[RX_BD(bd_prod)] = iru->iru_idxs[i];
		bd_prod = bxe_rx_bd_next(fp, bd_prod);
	}
	fp->rx_bd_prod = bd_prod;
}

static void
bxe_isc_rxd_flush(void *arg, uint16_t qid, uint8_t flid __unused,
    qidx_t pidx __unused)
{
	struct bxe_softc *sc = arg;
	struct bxe_fastpath *fp = &sc->fp[qid];

	bxe_update_rx_prod(sc, fp, fp->rx_bd_prod, fp->rx_cq_prod,
	    fp->rx_sge_prod);
}
