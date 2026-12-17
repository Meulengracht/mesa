/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * Handle tables of the V3D device layer for Vali.
 *
 * Device handles, buffer handles, sync object handles and sync file handles
 * all come from a table like this. A handle holds a slot index and the
 * generation of that slot:
 *
 *    bits 0 to 15    slot index + 1, so a handle is never 0
 *    bits 16 to 30   generation of the slot, 1 to 32767
 *    bit 31          always 0, so a handle also fits a positive int
 *
 * Each time a slot is used again its generation changes. A handle that was
 * removed therefore does not find the next object in the same slot. This
 * holds until the same slot has been used 32767 more times.
 *
 * A table does no locking. Its user decides which lock protects it. A zeroed
 * table is an empty table, so a static table needs no initialization.
 */

#ifndef V3D_VALI_HANDLES_H
#define V3D_VALI_HANDLES_H

#include <stdint.h>

/* One slot. A free slot has no object and links to the next free slot. */
struct v3d_vali_handle_slot {
   void *object;
   uint32_t generation;
   uint32_t next_free;
};

/*
 * slots: Array of capacity slots. Grows when no slot is free.
 * first_free: Index of the first free slot. An index at or past capacity,
 *             such as V3D_VALI_HANDLES_NO_SLOT, means no slot is free.
 */
struct v3d_vali_handle_table {
   struct v3d_vali_handle_slot *slots;
   uint32_t capacity;
   uint32_t first_free;
};

/* Marks the end of the free slot list. */
#define V3D_VALI_HANDLES_NO_SLOT UINT32_MAX

void v3d_vali_handles_init(struct v3d_vali_handle_table *table);

/** Free the slot array. The objects in the table are not touched. */
void v3d_vali_handles_fini(struct v3d_vali_handle_table *table);

/**
 * Put an object in the table.
 *
 * \param object Must not be NULL.
 * \return The handle, or 0 with errno ENOMEM, or EMFILE when the table holds
 *         the largest number of objects a handle can name.
 */
uint32_t v3d_vali_handles_add(struct v3d_vali_handle_table *table, void *object);

/** \return The object of a handle, or NULL for an unknown or removed handle. */
void *v3d_vali_handles_find(const struct v3d_vali_handle_table *table,
                            uint32_t handle);

/**
 * Take an object out of the table. The handle stops working at once.
 *
 * \return The object, or NULL for an unknown or removed handle.
 */
void *v3d_vali_handles_remove(struct v3d_vali_handle_table *table,
                              uint32_t handle);

/**
 * Take any object out of the table. Used to empty a table.
 *
 * \return An object, or NULL when the table is empty.
 */
void *v3d_vali_handles_remove_any(struct v3d_vali_handle_table *table);

#endif /* V3D_VALI_HANDLES_H */
