/*
  motion_defaults.h - the numbers more than one part of the firmware has to agree on.

  Pure: no grbl, no globals, so the host tests include this same header and the plugin, the
  sequence planner and the status field the page reads all come from ONE definition.

  This file exists because "the probe lifts the wrong amount" was three hand-synced copies of
  the same number - one in the sequence planner, one in the heightmap plugin and one in the
  web page - each carrying a comment telling the next reader to keep it in step by hand.
*/
#pragma once

/* THE clearance above the probed surface: the retract after Probe Z0, the default bit lift,
   the lift a grid run makes between two probe points, and the buffer a rapid descent may not
   cross (half of it is the guard's margin). 2 mm clears a PCB's ~0.1 mm deviation with room
   to spare and keeps every step from climbing towards the switch.

   It is NOT the Return-to-WCS end point (5 mm): that is a repositioning height, not a
   processing one, and it is not measured from a probed surface. */
#define PCB_CLEARANCE_MM 2.0f
