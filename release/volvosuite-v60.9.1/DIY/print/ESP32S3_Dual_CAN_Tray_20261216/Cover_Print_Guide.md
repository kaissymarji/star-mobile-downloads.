# Quick lift-off cover for the ESP32-S3 dual-CAN tray

Use `ESP32S3_Dual_CAN_Quick_Lift_Cover.stl` for a cover that lightly grips the tray with two small PETG friction bumps. Use `ESP32S3_Dual_CAN_Gravity_Cover.stl` if you prefer a looser cover that lifts without any snap force. Both fit the existing `ESP32S3_Dual_CAN_Open_Tray.stl`; the tray does not need to be reprinted.

The cover is a vented, removable one-piece shell. It stands about **27.2 mm** high and has **26 mm** from the tray underside to the inside of its roof. The tallest installed board/terminal was measured at about 20 mm above the green carrier underside; with the carrier supported on the 2 mm tray ribs, that leaves roughly **4 mm** above the electronics. Check that no jumper wire or connector rises into that space on your assembled unit. Adjust `roof_inner_z` in the editable SCAD file if needed before printing.

The high-Y end over the green carrier is completely open, leaving **both ESP USB-C ports** accessible. The CAN-side skirt is omitted from Y=31.5 to 76.5 mm, so the cover lifts clear of the OBD cable clip and its two tie anchors. The roof has large ventilation windows for light weight, LED visibility, and less print time. A front finger notch makes removal easy.

Print the STL **in its supplied orientation, broad roof face on the bed**, using PETG, a 0.4 mm nozzle, 0.20–0.24 mm layers, and **no supports**. The 1.2 mm roof and walls are sized for approximately three 0.4 mm extrusion lines. Use a small brim only if a corner lifts from your bed. The fast cover is a closed manifold mesh with an estimated 20 g of PETG; actual print time depends on your slicer. The two detents are intentionally very mild (0.18 mm nominal interference), but printer tolerances vary. If the first fit is tight, print the gravity version or set `soft_detents=false` in the SCAD source.

The cover is a quick bench guard, not a sealed enclosure. The CAN wiring and cable paths shown in the previews are physical placement illustrations, not electrical pinout instructions.
