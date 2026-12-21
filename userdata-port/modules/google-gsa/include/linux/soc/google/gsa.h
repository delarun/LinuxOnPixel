/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Google GSA (security core) interface for other drivers
 *
 * Copyright (C) 2021 Google LLC
 */
#ifndef __LINUX_SOC_GOOGLE_GSA_H
#define __LINUX_SOC_GOOGLE_GSA_H

#include <linux/types.h>

struct device;

/* enum gsa_aoc_state: what GSA_AOC_GET_STATE returns */
#define GSA_AOC_STATE_INACTIVE		0	/* not loaded, in reset */
#define GSA_AOC_STATE_LOADED		1	/* loaded, in reset */
#define GSA_AOC_STATE_RUNNING		2

/* enum gsa_aoc_cmd */
#define GSA_AOC_GET_STATE		0
#define GSA_AOC_START			1
#define GSA_AOC_SHUTDOWN		4
#define GSA_AOC_RELEASE_RESET		5
#define GSA_AOC_RESET			6

/* The AoC image header the GSA authenticates is always 4 KiB */
#define GSA_AOC_HEADER_SIZE		4096

/*
 * GSA KDN (Key Distribution Network) interface for UFS inline encryption.
 * There are 16 hardware keyslots; slot 15 is reserved for CMVP zero-key
 * self-tests, leaving 15 usable slots (0..14).
 */
#define GSA_KDN_SLOT_NUM		15

enum gsa_kdn_op_mode {
	GSA_KDN_FMP_MODE	= 0,
	GSA_KDN_HW_KDF_MODE	= 1,
	GSA_KDN_SW_KDF_MODE	= 2,
};

enum gsa_kdn_ufs_descr_type {
	GSA_KDN_UFS_DESCR_TYPE_PRDT	= 0,
	GSA_KDN_UFS_DESCR_TYPE_UTRD	= 1,
};

struct device *gsa_get_device(struct device *client);
void gsa_put_device(struct device *gsa);

int gsa_load_aoc_fw_image(struct device *gsa, dma_addr_t header,
			  phys_addr_t body);
int gsa_send_aoc_cmd(struct device *gsa, u32 cmd);
int gsa_unload_aoc_fw_image(struct device *gsa);

int gsa_kdn_set_operating_mode(struct device *gsa,
			       enum gsa_kdn_op_mode mode,
			       enum gsa_kdn_ufs_descr_type descr);
int gsa_kdn_derive_raw_secret(struct device *gsa, void *buf, size_t buf_sz,
			      const void *key_blob, size_t key_blob_len);
int gsa_kdn_program_key(struct device *gsa, u32 slot,
			const void *key_blob, size_t key_blob_len);
int gsa_kdn_restore_keys(struct device *gsa);

/* Mailbox transport for GSA child drivers (e.g. gsa-gsc) */
int gsa_send_cmd(struct device *gsa, u32 cmd,
		 const u32 *req_args, u32 req_argc,
		 u32 *rsp_args, u32 rsp_max);
int gsa_send_dma_cmd(struct device *gsa, u32 cmd,
		     const u32 *req_args, u32 req_argc,
		     u32 *rsp_args, u32 rsp_max);

#endif /* __LINUX_SOC_GOOGLE_GSA_H */
