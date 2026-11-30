/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Sdm845CmdDb.h - the command DB reader, so a vote can find its address.
 *
 * Measured on the device (live FDT, work/tmp/live-fdt/enchilada-live.dtb):
 *
 *   /soc/qcom,cmd-db@861e0000 {
 *       compatible = "qcom,cmd-db";
 *       reg = <0x0c3f000c 0x8>;
 *   };
 *
 * /soc declares #address-cells = <1>, #size-cells = <1> and
 * ranges = <0 0 0 0xffffffff>, so that reg is one address and an eight-byte
 * length.  Eight bytes cannot hold the table: the driver's own header is 144
 * bytes before a single entry.  So this reg is not the window, and the address
 * the node is named after (0x861e0000) lies inside the board's
 * removed@85fc0000 carve-out (0x85fc0000 + 0x4b40000) -- the table sits in
 * RAM the vendor kernel hides from itself, and the bootloader hands over the
 * base and the length.  Both are therefore parameters, exactly like the rail
 * address Sdm845Rpmpd refuses to invent.
 *
 * The format, quoted from drivers/soc/qcom/cmd-db.c (v6.6).  Sizes are given
 * in the prose rather than inside the quoted bodies so that this comment does
 * not nest a block comment inside a block comment:
 *
 *   static const u8 CMD_DB_MAGIC[] = { 0xdb, 0x30, 0x03, 0x0c };
 *
 *   struct entry_header {
 *           u8 id[8];
 *           __le32 priority[NUM_PRIORITY];
 *           __le32 addr;
 *           __le16 len;
 *           __le16 offset;
 *   };
 *
 * NUM_PRIORITY is 2, so entry_header is 8 + 8 + 4 + 2 + 2 = 24 bytes.
 *
 *   struct rsc_hdr {
 *           __le16 slv_id;
 *           __le16 header_offset;
 *           __le16 data_offset;
 *           __le16 cnt;
 *           __le16 version;
 *           __le16 reserved[3];
 *   };
 *
 * rsc_hdr is 5 * 2 + 3 * 2 = 16 bytes.
 *
 *   struct cmd_db_header {
 *           __le32 version;
 *           u8 magic[4];
 *           struct rsc_hdr header[MAX_SLV_ID];
 *           __le32 checksum;
 *           __le32 reserved;
 *           u8 data[];
 *   };
 *
 * MAX_SLV_ID is 8, so the header is 4 + 4 + 8 * 16 + 4 + 4 = 144 bytes.
 *
 *   #define MAX_SLV_ID              8
 *   #define SLAVE_ID_MASK           0x7
 *   #define SLAVE_ID_SHIFT          16
 *
 * Lookup (cmd_db_get_header): the query is padded to sizeof(ent->id) with
 * strncpy and compared over all eight bytes, so "cx.lvl" only matches an
 * entry whose id field is exactly those six bytes and two NULs; the slave
 * headers are walked in order and a zero slv_id ends the walk; an entry's
 * aux data lives at data + rsc_hdr.data_offset + ent->offset and is
 * ent->len bytes long; the address is le32(ent->addr).
 *
 * Deliberate omissions, each because the driver does the same:
 *   - the checksum is not verified (cmd_db_header.checksum is documented as
 *     unused), and neither is a per-slave version beyond reporting it;
 *   - there is no write path: the table is read-only firmware data;
 *   - a query longer than eight bytes is refused rather than truncated.
 *     strncpy() would silently cut it to eight and alias two resources; a
 *     caller that asks for a key the DB cannot hold gets Argument instead.
 */

#ifndef SDM845_CMD_DB_H
#define SDM845_CMD_DB_H

#include <stdint.h>

#define SDM845_CMD_DB_MAGIC_0 0xdbu
#define SDM845_CMD_DB_MAGIC_1 0x30u
#define SDM845_CMD_DB_MAGIC_2 0x03u
#define SDM845_CMD_DB_MAGIC_3 0x0cu

#define SDM845_CMD_DB_ID_SIZE 8u
#define SDM845_CMD_DB_ENTRY_SIZE 24u
#define SDM845_CMD_DB_RSC_HEADER_SIZE 16u
#define SDM845_CMD_DB_MAX_SLAVES 8u
#define SDM845_CMD_DB_HEADER_SIZE 144u
#define SDM845_CMD_DB_MIN_REGION 160u
#define SDM845_CMD_DB_SLAVE_SHIFT 16u
#define SDM845_CMD_DB_SLAVE_MASK 0x7u

typedef enum {
    Sdm845CmdDbSuccess = 0,
    Sdm845CmdDbArgument,
    Sdm845CmdDbBadMagic,
    Sdm845CmdDbTruncated,
    Sdm845CmdDbBadSlave,
    Sdm845CmdDbIdNotFound,
    Sdm845CmdDbAuxOutOfRange,
    Sdm845CmdDbStatusCount
} Sdm845CmdDbStatus;

/*
 * Byte reads at `offset` from the region base.  Returns 0 on success and
 * any other value on failure; the reader never asks for a range it has not
 * proved to be inside [base, base + size).
 */
typedef struct {
    const void *cookie;
    int (*read)(const void *cookie, uint32_t offset, void *dst, uint32_t len);
} Sdm845CmdDbIo;

typedef struct {
    char id[SDM845_CMD_DB_ID_SIZE + 1u]; /* NUL-terminated copy of the key */
    uint32_t address;
    uint32_t aux_offset;                 /* relative to the region base */
    uint16_t aux_length;
    uint16_t slave;
    uint16_t version;
} Sdm845CmdDbEntry;

typedef struct {
    Sdm845CmdDbIo io;
    uint32_t base;
    uint32_t size;
    uint32_t version;
    uint16_t slaves;
    uint16_t entries;
} Sdm845CmdDb;

/*
 * The reader is a C implementation, and one of its callers is C++
 * (drivers/Adreno650/NativeAdrenoService.cpp, through ShengGmu.h).  Without
 * this guard the C++ side mangles Sdm845CmdDbAttach/Lookup and the link asks
 * for __Z17Sdm845CmdDbAttach... while the archive holds _Sdm845CmdDbAttach:
 * the kernel link failed with exactly that pair on 2026-11-30.
 */
#ifdef __cplusplus
extern "C" {
#endif

Sdm845CmdDbStatus Sdm845CmdDbAttach(Sdm845CmdDb *db, Sdm845CmdDbIo io,
                                   uint32_t base, uint32_t size);
Sdm845CmdDbStatus Sdm845CmdDbLookup(const Sdm845CmdDb *db, const char *id,
                                    Sdm845CmdDbEntry *entry);
Sdm845CmdDbStatus Sdm845CmdDbLookupAddress(const Sdm845CmdDb *db,
                                           const char *id, uint32_t *address);
Sdm845CmdDbStatus Sdm845CmdDbReadAux(const Sdm845CmdDb *db,
                                     const Sdm845CmdDbEntry *entry, void *dst,
                                     uint32_t capacity, uint32_t *copied);
const char *Sdm845CmdDbStatusName(Sdm845CmdDbStatus status);

#ifdef __cplusplus
}
#endif

#endif /* SDM845_CMD_DB_H */