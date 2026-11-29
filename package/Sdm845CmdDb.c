/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Sdm845CmdDb.c - read drivers/soc/qcom/cmd-db.c's tables out of a window.
 *
 * The window's base and length come from the caller (see the header comment:
 * the live FDT's reg is eight bytes, far too small for a 144-byte header, and
 * the address the node is named after is inside a carve-out).  Every read is
 * bounds-checked against that window before it is issued, so a corrupt or
 * truncated table reports Truncated instead of walking into memory that
 * belongs to something else.
 */

#include "Sdm845CmdDb.h"

#include <stddef.h>
#include <string.h>

static const char *const kStatusNames[Sdm845CmdDbStatusCount] = {
    "success",
    "argument",
    "bad magic",
    "truncated region",
    "bad slave id",
    "id not found",
    "aux data beyond the region",
};

static int range_ok(const Sdm845CmdDb *db, uint32_t offset, uint32_t length) {
    if (db == NULL) {
        return 0;
    }
    if (offset > db->size || length > db->size - offset) {
        return 0;
    }
    return 1;
}

static Sdm845CmdDbStatus read_bytes(const Sdm845CmdDb *db, uint32_t offset,
                                    void *dst, uint32_t length) {
    if (db->io.read == NULL) {
        return Sdm845CmdDbArgument;
    }
    if (!range_ok(db, offset, length)) {
        return Sdm845CmdDbTruncated;
    }
    if (db->io.read(db->io.cookie, offset, dst, length) != 0) {
        return Sdm845CmdDbTruncated;
    }
    return Sdm845CmdDbSuccess;
}

static Sdm845CmdDbStatus read_u16(const Sdm845CmdDb *db, uint32_t offset,
                                  uint16_t *value) {
    uint8_t bytes[2];
    Sdm845CmdDbStatus status = read_bytes(db, offset, bytes, sizeof(bytes));
    if (status != Sdm845CmdDbSuccess) {
        return status;
    }
    *value = (uint16_t)((uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8));
    return Sdm845CmdDbSuccess;
}

static Sdm845CmdDbStatus read_u32(const Sdm845CmdDb *db, uint32_t offset,
                                  uint32_t *value) {
    uint8_t bytes[4];
    Sdm845CmdDbStatus status = read_bytes(db, offset, bytes, sizeof(bytes));
    if (status != Sdm845CmdDbSuccess) {
        return status;
    }
    *value = (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
             ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
    return Sdm845CmdDbSuccess;
}

/* The slave's header, at 8 + 16 * index (after version and magic). */
static Sdm845CmdDbStatus read_slave_header(const Sdm845CmdDb *db, uint32_t index,
                                           uint16_t *slave, uint16_t *header_offset,
                                           uint16_t *data_offset, uint16_t *count,
                                           uint16_t *version) {
    uint32_t offset = 8u + (index * SDM845_CMD_DB_RSC_HEADER_SIZE);
    Sdm845CmdDbStatus status = read_u16(db, offset + 0u, slave);
    if (status != Sdm845CmdDbSuccess) {
        return status;
    }
    status = read_u16(db, offset + 2u, header_offset);
    if (status != Sdm845CmdDbSuccess) {
        return status;
    }
    status = read_u16(db, offset + 4u, data_offset);
    if (status != Sdm845CmdDbSuccess) {
        return status;
    }
    status = read_u16(db, offset + 6u, count);
    if (status != Sdm845CmdDbSuccess) {
        return status;
    }
    return read_u16(db, offset + 8u, version);
}

Sdm845CmdDbStatus Sdm845CmdDbAttach(Sdm845CmdDb *db, Sdm845CmdDbIo io,
                                    uint32_t base, uint32_t size) {
    uint8_t magic[4];
    uint32_t version = 0u;
    uint32_t index;
    uint16_t slaves = 0u;
    uint16_t entries = 0u;
    Sdm845CmdDbStatus status;

    if (db == NULL || io.read == NULL) {
        return Sdm845CmdDbArgument;
    }
    memset(db, 0, sizeof(*db));
    db->io = io;
    db->base = base;
    db->size = size;
    if (size < SDM845_CMD_DB_HEADER_SIZE) {
        return Sdm845CmdDbTruncated;
    }

    status = read_u32(db, 0u, &version);
    if (status != Sdm845CmdDbSuccess) {
        return status;
    }
    status = read_bytes(db, 4u, magic, sizeof(magic));
    if (status != Sdm845CmdDbSuccess) {
        return status;
    }
    if (magic[0] != SDM845_CMD_DB_MAGIC_0 || magic[1] != SDM845_CMD_DB_MAGIC_1 ||
        magic[2] != SDM845_CMD_DB_MAGIC_2 || magic[3] != SDM845_CMD_DB_MAGIC_3) {
        return Sdm845CmdDbBadMagic;
    }

    for (index = 0u; index < SDM845_CMD_DB_MAX_SLAVES; index++) {
        uint16_t slave = 0u;
        uint16_t header_offset = 0u;
        uint16_t data_offset = 0u;
        uint16_t count = 0u;
        uint16_t slave_version = 0u;
        status = read_slave_header(db, index, &slave, &header_offset, &data_offset,
                                   &count, &slave_version);
        if (status != Sdm845CmdDbSuccess) {
            return status;
        }
        if (slave == 0u) {
            break;
        }
        if (slave > SDM845_CMD_DB_SLAVE_MASK) {
            return Sdm845CmdDbBadSlave;
        }
        /* The entry array must sit inside the window, or a lookup cannot
         * honestly walk it later. */
        if (!range_ok(db, SDM845_CMD_DB_HEADER_SIZE + (uint32_t)header_offset,
                      (uint32_t)count * SDM845_CMD_DB_ENTRY_SIZE)) {
            return Sdm845CmdDbTruncated;
        }
        slaves++;
        entries = (uint16_t)(entries + count);
    }

    db->version = version;
    db->slaves = slaves;
    db->entries = entries;
    return Sdm845CmdDbSuccess;
}

Sdm845CmdDbStatus Sdm845CmdDbLookup(const Sdm845CmdDb *db, const char *id,
                                    Sdm845CmdDbEntry *entry) {
    uint8_t query[SDM845_CMD_DB_ID_SIZE];
    uint32_t length;
    uint32_t index;

    if (db == NULL || id == NULL || entry == NULL) {
        return Sdm845CmdDbArgument;
    }
    if (db->size < SDM845_CMD_DB_HEADER_SIZE) {
        return Sdm845CmdDbTruncated;
    }
    length = (uint32_t)strlen(id);
    if (length == 0u || length > SDM845_CMD_DB_ID_SIZE) {
        return Sdm845CmdDbArgument;
    }
    memset(query, 0, sizeof(query));
    memcpy(query, id, length);

    for (index = 0u; index < SDM845_CMD_DB_MAX_SLAVES; index++) {
        uint16_t slave = 0u;
        uint16_t header_offset = 0u;
        uint16_t data_offset = 0u;
        uint16_t count = 0u;
        uint16_t version = 0u;
        uint32_t slot;

        Sdm845CmdDbStatus status =
            read_slave_header(db, index, &slave, &header_offset, &data_offset,
                              &count, &version);
        if (status != Sdm845CmdDbSuccess) {
            return status;
        }
        if (slave == 0u) {
            break;
        }
        if (slave > SDM845_CMD_DB_SLAVE_MASK) {
            return Sdm845CmdDbBadSlave;
        }

        for (slot = 0u; slot < count; slot++) {
            uint32_t at = SDM845_CMD_DB_HEADER_SIZE + (uint32_t)header_offset +
                          (slot * SDM845_CMD_DB_ENTRY_SIZE);
            uint8_t stored[SDM845_CMD_DB_ID_SIZE];

            status = read_bytes(db, at, stored, sizeof(stored));
            if (status != Sdm845CmdDbSuccess) {
                return status;
            }
            if (memcmp(stored, query, sizeof(query)) != 0) {
                continue;
            }

            memset(entry, 0, sizeof(*entry));
            memcpy(entry->id, stored, sizeof(stored));
            entry->id[SDM845_CMD_DB_ID_SIZE] = '\0';
            entry->slave = slave;
            entry->version = version;
            status = read_u32(db, at + 16u, &entry->address);
            if (status != Sdm845CmdDbSuccess) {
                return status;
            }
            status = read_u16(db, at + 20u, &entry->aux_length);
            if (status != Sdm845CmdDbSuccess) {
                return status;
            }
            {
                uint16_t aux = 0u;
                status = read_u16(db, at + 22u, &aux);
                if (status != Sdm845CmdDbSuccess) {
                    return status;
                }
                entry->aux_offset = SDM845_CMD_DB_HEADER_SIZE + (uint32_t)data_offset +
                                    (uint32_t)aux;
            }
            if (entry->aux_length > 0u &&
                !range_ok(db, entry->aux_offset, entry->aux_length)) {
                return Sdm845CmdDbAuxOutOfRange;
            }
            return Sdm845CmdDbSuccess;
        }
    }

    return Sdm845CmdDbIdNotFound;
}

Sdm845CmdDbStatus Sdm845CmdDbLookupAddress(const Sdm845CmdDb *db, const char *id,
                                           uint32_t *address) {
    Sdm845CmdDbEntry entry;
    Sdm845CmdDbStatus status;

    if (address == NULL) {
        return Sdm845CmdDbArgument;
    }
    status = Sdm845CmdDbLookup(db, id, &entry);
    if (status != Sdm845CmdDbSuccess) {
        return status;
    }
    if (entry.address == 0u) {
        /* An entry whose address is zero is not a resource anybody can vote
         * on; reporting success would make the caller send a command to the
         * DB itself. */
        return Sdm845CmdDbIdNotFound;
    }
    *address = entry.address;
    return Sdm845CmdDbSuccess;
}

Sdm845CmdDbStatus Sdm845CmdDbReadAux(const Sdm845CmdDb *db,
                                     const Sdm845CmdDbEntry *entry, void *dst,
                                     uint32_t capacity, uint32_t *copied) {
    Sdm845CmdDbStatus status;

    if (db == NULL || entry == NULL) {
        return Sdm845CmdDbArgument;
    }
    if (copied != NULL) {
        *copied = 0u;
    }
    if (entry->aux_length == 0u) {
        return Sdm845CmdDbSuccess;
    }
    if (dst == NULL || capacity < entry->aux_length) {
        return Sdm845CmdDbTruncated;
    }
    status = read_bytes(db, entry->aux_offset, dst, entry->aux_length);
    if (status != Sdm845CmdDbSuccess) {
        return status;
    }
    if (copied != NULL) {
        *copied = entry->aux_length;
    }
    return Sdm845CmdDbSuccess;
}

const char *Sdm845CmdDbStatusName(Sdm845CmdDbStatus status) {
    if ((unsigned)status >= (unsigned)Sdm845CmdDbStatusCount) {
        return "unknown";
    }
    return kStatusNames[status];
}