/*
 * Copyright (C) Bruli, 2026-2027
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see
 * <https://www.gnu.org/licenses/>.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/*
 * vmsrt.h - the public headers of libvmsrt's core in one
 *
 * The cluster's headers (starlet.h and the definitions it needs) are not
 * among them: a library built without the cluster's part, the default, has
 * no routine they declare.
 */
#ifndef __VMSRT_LOADED
#define __VMSRT_LOADED 1

#include "descrip.h"
#include "ssdef.h"
#include "stsdef.h"
#include "libdef.h"
#include "libvmdef.h"
#include "strdef.h"
#include "lib$routines.h"
#include "ots$routines.h"
#include "str$routines.h"
#include "vrt$routines.h"

#endif
