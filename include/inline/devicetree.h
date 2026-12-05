/* Generated from devicetree_lib.sfd (bias=6)
 * devicetree.resource is a RESOURCE (not a library) — no standard Open/Close/Expunge stubs.
 * DT_OpenKey is the FIRST function at LVO -6.
 * Source: https://github.com/michalsc/devicetree.resource */
#ifndef _INLINE_DEVICETREE_H
#define _INLINE_DEVICETREE_H
#ifndef __INLINE_MACROS_H
#include <inline/macros.h>
#endif
#ifndef DEVICETREE_BASE_NAME
#define DEVICETREE_BASE_NAME DeviceTreeBase
#endif
#define DT_OpenKey(name) \
  LP1(0x06, APTR, DT_OpenKey, CONST_STRPTR, name, a0, , DEVICETREE_BASE_NAME)
#define DT_CloseKey(key) \
  LP1NR(0x0c, DT_CloseKey, APTR, key, a0, , DEVICETREE_BASE_NAME)
#define DT_GetChild(key,prev) \
  LP2(0x12, APTR, DT_GetChild, APTR, key, a0, APTR, prev, a1, , DEVICETREE_BASE_NAME)
#define DT_FindProperty(key,prop) \
  LP2(0x18, APTR, DT_FindProperty, APTR, key, a0, CONST_STRPTR, prop, a1, , DEVICETREE_BASE_NAME)
#define DT_GetProperty(key,prev) \
  LP2(0x1e, APTR, DT_GetProperty, APTR, key, a0, APTR, prev, a1, , DEVICETREE_BASE_NAME)
#define DT_GetPropLen(prop) \
  LP1(0x24, ULONG, DT_GetPropLen, APTR, prop, a0, , DEVICETREE_BASE_NAME)
#define DT_GetPropName(prop) \
  LP1(0x2a, CONST_STRPTR, DT_GetPropName, APTR, prop, a0, , DEVICETREE_BASE_NAME)
#define DT_GetPropValue(prop) \
  LP1(0x30, CONST_APTR, DT_GetPropValue, APTR, prop, a0, , DEVICETREE_BASE_NAME)
#define DT_GetParent(key) \
  LP1(0x36, APTR, DT_GetParent, APTR, key, a0, , DEVICETREE_BASE_NAME)
#define DT_GetKeyName(key) \
  LP1(0x3c, CONST_STRPTR, DT_GetKeyName, APTR, key, a0, , DEVICETREE_BASE_NAME)
#define DT_FindPropertyRecursive(key,prop) \
  LP2(0x42, APTR, DT_FindPropertyRecursive, APTR, key, a0, CONST_STRPTR, prop, a1, , DEVICETREE_BASE_NAME)
#endif
