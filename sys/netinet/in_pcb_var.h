/*-
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Copyright (c) 1982, 1986, 1990, 1993
 *	The Regents of the University of California.
 * Copyright (c) 2010-2011 Juniper Networks, Inc.
 * All rights reserved.
 *
 * Portions of this software were developed by Robert N. M. Watson under
 * contract to Juniper Networks, Inc.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. Neither the name of the University nor the names of its contributors
 *    may be used to endorse or promote products derived from this software
 *    without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE REGENTS AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE REGENTS OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

#ifndef _NETINET_IN_PCB_VAR_H_
#define _NETINET_IN_PCB_VAR_H_

/*
 * Definitions shared between netinet/in_pcb.c and netinet6/in6_pcb.c
 */

#define	INP_UNCONNECTED	0x04000000	/* Not inserted into hashes. */
#define	INP_INLBGROUP	0x01000000	/* Inserted into inpcblbgroup. */

/*
 * The inpcb database change context used by bind(2) and connect(2) operations.
 * Normally it is located on the stack and is initialized like this:
 *	struct inpcbinfo_ctx ipictx = {
 *		.pcbinfo = pcbinfo
 *	};
 */
struct inpcbinfo_ctx {
	struct inpcbinfo	*pcbinfo;
	struct inpbucket	*ebucket,	/* Target exact bucket */
				*wbucket,	/* Target(or old) wild bucket */
				*pbucket;	/* Port bucket */
	struct lbgroupbucket	*lbbucket;	/* Load balancer bucket */
};

#define	INPBUCKET_LOCK(bucket)		mtx_lock(&(bucket)->lock)
#define	INPBUCKET_UNLOCK(bucket)	mtx_unlock(&(bucket)->lock)
#define	INPBUCKET_LOCK_ASSERT(bucket)	mtx_assert(&(bucket)->lock, MA_OWNED)

#define	IPI_LOCK(ipi)	INPBUCKET_LOCK(&(ipi)->ipi_list_unconn)
#define	IPI_UNLOCK(ipi)	INPBUCKET_UNLOCK(&(ipi)->ipi_list_unconn)
#define	IPI_LOCK_ASSERT(ipi)	INPBUCKET_LOCK_ASSERT(&(ipi)->ipi_list_unconn)

static inline void
inpcbinfo_ctx_wildlock(struct inpcbinfo_ctx *ipictx, uint16_t lport)
{
	if (ipictx->wbucket == NULL) {
		ipictx->wbucket = &ipictx->pcbinfo->ipi_hash_wild[
		    INP_PCBHASH_WILD(lport, ipictx->pcbinfo->ipi_hashmask)];
		INPBUCKET_LOCK(ipictx->wbucket);
	} else {
		MPASS(ipictx->wbucket == &ipictx->pcbinfo->ipi_hash_wild[
		    INP_PCBHASH_WILD(lport, ipictx->pcbinfo->ipi_hashmask)]);
		INPBUCKET_LOCK_ASSERT(ipictx->wbucket);
	}
}

static inline void
inpcbinfo_ctx_portlock(struct inpcbinfo_ctx *ipictx, uint16_t lport)
{
	if (ipictx->pbucket == NULL) {
		ipictx->pbucket = &ipictx->pcbinfo->ipi_porthash[
		    INP_PCBPORTHASH(lport, ipictx->pcbinfo->ipi_porthashmask)];
		INPBUCKET_LOCK(ipictx->pbucket);
	} else {
		MPASS(ipictx->pbucket == &ipictx->pcbinfo->ipi_porthash[
		    INP_PCBPORTHASH(lport, ipictx->pcbinfo->ipi_porthashmask)]);
		INPBUCKET_LOCK_ASSERT(ipictx->pbucket);
	}
}

static inline void
inpcbinfo_ctx_release(struct inpcbinfo_ctx *ipictx)
{
	if (ipictx->ebucket != NULL)
		INPBUCKET_UNLOCK(ipictx->ebucket);
	if (ipictx->wbucket != NULL)
		INPBUCKET_UNLOCK(ipictx->wbucket);
	if (ipictx->pbucket != NULL)
		INPBUCKET_UNLOCK(ipictx->pbucket);
	if (ipictx->lbbucket != NULL)
		INPBUCKET_UNLOCK(ipictx->lbbucket);
}

void	inp_lock(struct inpcb *inp, const inp_lookup_t lock);
void	inp_unlock(struct inpcb *inp, const inp_lookup_t lock);
int	inp_trylock(struct inpcb *inp, const inp_lookup_t lock);
bool	inp_smr_lock(struct inpcb *, const inp_lookup_t);
int	in_pcb_lport(struct inpcbinfo_ctx *, struct inpcb *, struct in_addr *,
	    u_short *, struct ucred *, int);
int	in_pcb_lport_dest(struct inpcbinfo_ctx *ipictx,
	    struct inpcb *inp, const struct sockaddr *lsa,
	    const struct sockaddr *fsa, u_short fport, struct ucred *cred,
	    int lookupflags, u_short *lportp);
struct inpcb *in_pcblookup_local(struct inpcbinfo_ctx *, struct in_addr,
	    u_short, int, int, struct ucred *);
struct inpcb *in6_pcblookup_local(struct inpcbinfo_ctx *,
	    const struct in6_addr *, u_short, int, int, struct ucred *);
struct inpcb *in6_pcblookup_internal(struct inpcbinfo_ctx *ipictx,
	    const struct in6_addr *faddr, u_int fport_arg,
	    const struct in6_addr *laddr, u_int lport_arg,
	    int lookupflags, int fib, const struct mbuf *m);
int     in_pcbinshash(struct inpcb *, struct inpcbinfo_ctx *);
void    in_pcbrehash(struct inpcb *, struct inpcbinfo_ctx *);
void    in_pcbremhash(struct inpcb *);
struct inpcblbgroup *in_pcblbgroup_find(struct inpcb *inp,
	    struct lbgroupbucket **bucket);

/* Slots per member, and the most a map may hold. */
#define	INPCBLB_SLOTS		64
#define	INPCBLB_SLOTS_MAX	4096

/* Receive-CPU window.  A CPU silent for two windows is forgotten. */
#define	INPCBLB_RXWINDOW	(10 * hz)

/* Two windows of per-CPU marks, in bytes. */
#define	INPCBLB_RXSEEN_SIZE	(2 * (mp_maxid + 1))

/* A receive CPU's run of slots. */
struct inpcblbrow {
	uint16_t	lr_first;
	uint16_t	lr_count;
};

/* Never modified once published. */
struct inpcblbmap {
	struct epoch_context lm_epoch_ctx;
	struct inpcblbrow *lm_row;	/* per CPU, after the slots */
	struct inpcb	*lm_slot[];
};

/*
 * Load balance groups used for the SO_REUSEPORT_LB socket option. Each group
 * (or unique address:port combination) can be re-used at most
 * INPCBLBGROUP_SIZMAX (256) times. The inpcbs are stored in il_inp which
 * is dynamically resized as processes bind/unbind to that specific group.
 */
struct inpcblbgroup {
	CK_LIST_ENTRY(inpcblbgroup) il_list;
	LIST_HEAD(, inpcb) il_pending;	/* PCBs waiting for listen() */
	struct epoch_context il_epoch_ctx;
	struct ucred	*il_cred;
	uint16_t	il_lport;			/* (c) */
	u_char		il_vflag;			/* (c) */
	uint8_t		il_numa_domain;
	int		il_fibnum;
	union in_dependaddr il_dependladdr;		/* (c) */
#define	il_laddr	il_dependladdr.id4_addr
#define	il6_laddr	il_dependladdr.id6_addr
	uint32_t	il_inpsiz; /* max count in il_inp[] (h) */
	uint32_t	il_inpcnt; /* cur count in il_inp[] (h) */
	uint32_t	il_pendcnt; /* cur count in il_pending (h) */
	struct inpcblbmap *il_map; /* selection map, or NULL (h) */
	uint8_t		*il_rxseen; /* per window, per CPU received (h) */
	uint32_t	il_rxwin;  /* window il_rxseen is marking (h) */
	u_int		il_rxtick; /* when that window was opened (h) */
	struct inpcb	*il_inp[];			/* (h) */
};

/* The map, unless steering is off or no CPU was marked for two windows. */
static inline const struct inpcblbmap *
in_pcblbgroup_map(const struct inpcblbgroup *grp)
{
	if (!V_in_pcblb_accept_cpu || (u_int)ticks -
	    atomic_load_acq_int(&grp->il_rxtick) > 2 * INPCBLB_RXWINDOW)
		return (NULL);
	return (atomic_load_consume_ptr(&grp->il_map));
}

/* Pick a member on this CPU: its map row, else the hash. */
static inline struct inpcb *
in_pcblbgroup_select(const struct inpcblbgroup *grp, uint32_t hash,
    const struct mbuf *m)
{
	const struct inpcblbmap *map;
	const struct inpcblbrow *row;
	struct inpcb *inp;
	uint32_t count;

	count = atomic_load_acq_int(&grp->il_inpcnt);
	if (count == 0)
		return (NULL);

	map = in_pcblbgroup_map(grp);
	if (map != NULL) {
		row = &map->lm_row[curcpu];
		if (row->lr_count != 0 && in_pcblb_rxhash(m)) {
			/* Mix; the scaling below uses the high bits. */
			hash ^= hash >> 16;
			hash *= 0x85ebca6b;
			hash ^= hash >> 13;
			hash *= 0xc2b2ae35;
			hash ^= hash >> 16;
			counter_u64_add(in_pcblb_by_map, 1);
			inp = map->lm_slot[row->lr_first + (uint32_t)
			    (((uint64_t)hash * row->lr_count) >> 32)];
			KASSERT(inp != NULL, ("%s: empty slot", __func__));
			return (inp);
		}
	}

	counter_u64_add(in_pcblb_by_hash, 1);
	inp = grp->il_inp[hash % count];
	KASSERT(inp != NULL, ("%s: inp == NULL", __func__));
	return (inp);
}

#endif /* !_NETINET_IN_PCB_VAR_H_ */
