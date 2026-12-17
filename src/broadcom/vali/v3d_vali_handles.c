/*
 * Copyright 2026 Philip Meulengracht
 * SPDX-License-Identifier: MIT
 */

/*
 * Handle tables of the V3D device layer for Vali. See v3d_vali_handles.h for
 * how a handle is built.
 */

#include "v3d_vali_handles.h"

#include <errno.h>
#include <stdlib.h>

/* Bits of the handle that hold the slot index + 1. */
#define V3D_VALI_HANDLE_SLOT_BITS 16
#define V3D_VALI_HANDLE_SLOT_MASK 0xffffu
/* Largest generation. Bit 31 of a handle stays 0. */
#define V3D_VALI_HANDLE_MAX_GENERATION 0x7fffu
/* Largest number of slots. Slot index + 1 must fit in the slot bits. */
#define V3D_VALI_HANDLE_MAX_SLOTS 0xffffu
/* Number of slots in a table when its first object is added. */
#define V3D_VALI_HANDLE_FIRST_CAPACITY 16u

void
v3d_vali_handles_init(struct v3d_vali_handle_table *table)
{
   table->slots = NULL;
   table->capacity = 0;
   table->first_free = V3D_VALI_HANDLES_NO_SLOT;
}

void
v3d_vali_handles_fini(struct v3d_vali_handle_table *table)
{
   free(table->slots);
   v3d_vali_handles_init(table);
}

/*
 * Make the table larger and put the new slots on the free list.
 * Returns 0, or -1 with errno ENOMEM or EMFILE.
 */
static int
v3d_vali_handles_grow(struct v3d_vali_handle_table *table)
{
   struct v3d_vali_handle_slot *slots;
   uint32_t capacity;

   if (table->capacity >= V3D_VALI_HANDLE_MAX_SLOTS) {
      errno = EMFILE;
      return -1;
   }

   capacity = table->capacity == 0 ? V3D_VALI_HANDLE_FIRST_CAPACITY
                                    : table->capacity * 2;
   if (capacity > V3D_VALI_HANDLE_MAX_SLOTS)
      capacity = V3D_VALI_HANDLE_MAX_SLOTS;

   slots = realloc(table->slots, capacity * sizeof(*slots));
   if (slots == NULL) {
      errno = ENOMEM;
      return -1;
   }

   /* The free list is empty when the table grows. The new slots become the
    * whole list, in index order.
    */
   for (uint32_t i = table->capacity; i < capacity; i++) {
      slots[i].object = NULL;
      slots[i].generation = 0;
      slots[i].next_free = i + 1 < capacity ? i + 1 : V3D_VALI_HANDLES_NO_SLOT;
   }
   table->first_free = table->capacity;
   table->slots = slots;
   table->capacity = capacity;
   return 0;
}

uint32_t
v3d_vali_handles_add(struct v3d_vali_handle_table *table, void *object)
{
   struct v3d_vali_handle_slot *slot;
   uint32_t index;

   /* A zeroed table has no slots, so its first free index is past the end. */
   if (table->first_free >= table->capacity &&
       v3d_vali_handles_grow(table) != 0)
      return 0;

   index = table->first_free;
   slot = &table->slots[index];
   table->first_free = slot->next_free;

   /* Generations run from 1 to the largest value and then start at 1 again. */
   slot->generation = slot->generation % V3D_VALI_HANDLE_MAX_GENERATION + 1;
   slot->object = object;
   slot->next_free = V3D_VALI_HANDLES_NO_SLOT;
   return (slot->generation << V3D_VALI_HANDLE_SLOT_BITS) | (index + 1);
}

/* Returns the slot a handle names, or NULL when the handle does not match. */
static struct v3d_vali_handle_slot *
v3d_vali_handles_slot(const struct v3d_vali_handle_table *table,
                      uint32_t handle)
{
   uint32_t index_plus_one = handle & V3D_VALI_HANDLE_SLOT_MASK;
   uint32_t generation = handle >> V3D_VALI_HANDLE_SLOT_BITS;
   struct v3d_vali_handle_slot *slot;

   if (index_plus_one == 0 || index_plus_one > table->capacity)
      return NULL;

   slot = &table->slots[index_plus_one - 1];
   if (slot->object == NULL || slot->generation != generation)
      return NULL;
   return slot;
}

void *
v3d_vali_handles_find(const struct v3d_vali_handle_table *table,
                      uint32_t handle)
{
   struct v3d_vali_handle_slot *slot = v3d_vali_handles_slot(table, handle);

   return slot != NULL ? slot->object : NULL;
}

/* Empty a slot and put it at the front of the free list. */
static void *
v3d_vali_handles_free_slot(struct v3d_vali_handle_table *table, uint32_t index)
{
   struct v3d_vali_handle_slot *slot = &table->slots[index];
   void *object = slot->object;

   slot->object = NULL;
   slot->next_free = table->first_free;
   table->first_free = index;
   return object;
}

void *
v3d_vali_handles_remove(struct v3d_vali_handle_table *table, uint32_t handle)
{
   struct v3d_vali_handle_slot *slot = v3d_vali_handles_slot(table, handle);

   if (slot == NULL)
      return NULL;
   return v3d_vali_handles_free_slot(table, (uint32_t)(slot - table->slots));
}

void *
v3d_vali_handles_remove_any(struct v3d_vali_handle_table *table)
{
   for (uint32_t i = 0; i < table->capacity; i++) {
      if (table->slots[i].object != NULL)
         return v3d_vali_handles_free_slot(table, i);
   }
   return NULL;
}
