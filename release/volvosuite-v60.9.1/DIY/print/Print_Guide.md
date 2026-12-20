# ESP32-S3 terminal-carrier wire organizer

This open tray is based on the two photos of your ESP32-S3 plugged into its **screw-terminal expansion board**, with the FRAM and CAN boards on loose wires. It has no display mount.

## Files

- `P3_ESP32_Terminal_Carrier_Organizer.stl` — ready to slice and print.
- `P3_ESP32_Terminal_Carrier_Organizer.scad` — editable OpenSCAD model.
- `P3_ESP32_Terminal_Carrier_Layout.png` — transparent placement mockup.
- `P3_ESP32_Terminal_Carrier_Organizer.png` — empty-tray preview.

## Size and fit

- Outside: **170 × 116 × 14.2 mm** (open top).
- Main carrier area: approximately **68 × 83 mm**; four raised/slotted mounting pads.
- Separate FRAM and CAN areas, wire combs, USB opening, and CAN harness exit.
- The carrier outline and mounting-hole spacing were **estimated from your photos**, which had no ruler. The mounting slots allow adjustment along the long axis. Check the carrier against the OpenSCAD model before committing to a long print.

## Print

- PETG, 0.4 mm nozzle, 0.20 mm layers, 4 walls, 20% infill.
- Print with the large flat bottom on the build plate. Supports are unnecessary.
- A small brim can help if your printer lifts long corners.
- A bed of at least **170 × 116 mm** is needed, plus any brim.

## Assemble

1. Disconnect USB and bench power. Put the ESP terminal carrier in the large bay with its two USB-C connectors toward the wide end opening. Keep both green terminal rows accessible.
2. If the four carrier holes align with the raised slots, use four **M3 × 16 mm** screws, washers with **at least 10 mm outside diameter**, and M3 nuts. Add stick-on feet under the tray so the nuts do not touch the table. Tighten gently. **If the holes do not align, do not drill the circuit board:** adjust the four mount coordinates in the SCAD file, or use removable foam tape on the raised pads.
3. Place the FRAM and CAN breakouts in their labeled bays. Use 2.5 mm zip ties through a suitable pair of slots, or thin removable foam tape. Keep their headers and screw terminals accessible.
4. Lay the loose Dupont leads between the comb teeth. Leave a small service loop at each board so a wire is not pulled out when the tray moves. Use the two slots near the CAN exit for a cable tie around the harness jacket, away from individual conductors.
5. Route the USB and CAN cables through the rim openings. Recheck every electrical connection before restoring power.

The tray organizes an **isolated bench prototype**. It does not provide electrical insulation, fusing, weather protection, or vehicle mounting. Keep the CEM's 12–14 V supply separate from the ESP's regulated power, as in the existing hardware wiring guide.
