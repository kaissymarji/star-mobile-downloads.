# ESP32-S3 open tray

The default STL holds the photographed green ESP32-S3 carrier and **two** narrow CAN transceiver boards. It prints flat as one open frame, with no supports. Both CAN boards have open header and screw-terminal ends. The carrier's USB end faces the open end of the tray.

The carrier is straight and parallel to the tray edges. See `ESP32S3_Dual_CAN_Straight_Layout.png` for a top view: **both USB-C ports face the unbridged short edge**. The layout image draws the measured board envelopes exactly; the internal ESP and USB details are for orientation. Any assembled-view illustration is conceptual and does not define electrical wiring.

| File | Contents | Size | PLA material estimate |
| --- | --- | --- | --- |
| `ESP32S3_Dual_CAN_Open_Tray.stl` | Carrier + two CAN boards | 133.6 × 88 × 9.2 mm | ~9.5 g |
| `ESP32S3_Single_CAN_Open_Tray.stl` | Carrier + one CAN board | 116.4 × 88 × 9.2 mm | ~8.5 g |
| `ESP32S3_Dual_CAN_FRAM_Open_Tray.stl` | Carrier + two CAN boards + FRAM | 133.6 × 88 × 9.2 mm | ~10.7 g |

The editable source is `esp32_s3_open_tray_v2.scad`. Its default is the dual CAN version. The carrier outline uses the ruler measurements 69.8 × 80.0 mm. Each CAN PCB outline uses 11.2 × 28.3 mm, with 0.8 mm side clearance at the low guide pads. The two CAN boards are separated by 6 mm. The wire corridor is 11 mm from the carrier outline to the CAN bay, with open-top comb slots 2.1 mm wide for insulated jumper leads. Two larger 3.2 × 5.2 mm cable-tie slots sit outside the **right CAN-side rail** for strain relief; the left carrier bay stays open.

The exterior cable cradle is sized for the photographed **7.2 mm OBD cable**. It sits on the **right CAN-transceiver side**, beside the CAN boards, so the CAN leads can stay short. The clip starts just beyond the board ends, clear of the CAN wire comb and connectors. It has an 8.2 mm inner width, a 6.8 mm top mouth, and two short flexible saddle sections. Press the cable down from above; it then runs parallel to the outside rail. The neighboring tie anchor provides strain relief. **PETG is recommended** for the flexing lips. With PLA, use the nearby tie anchor instead of repeatedly snapping the cable in and out. These dimensions are a first-print fit estimate because the cable jacket compliance has not been tested.

Print with the broad flat face on the bed, no supports, a 0.4 mm nozzle, and approximately 0.20–0.24 mm layers. A 2.5 mm cable tie can be threaded through each board's two support-rib slots before seating the board; a small piece of thin foam tape on the ribs is simpler. Keep tape and ties clear of the CAN header, terminal screws, and ESP USB ports. The optional M3 elongated slots in the SCAD source default to **off** because their 41 × 69 mm spacing is only an estimate from the photo; measure the actual hole centers before enabling them.

All three STLs rendered as simple, closed manifold meshes with no bad edge orientations. The default dual tray uses 7.66 cm³ of plastic; at 4 mm³/s that is about 32 minutes of extrusion alone, excluding travel, acceleration, and cooling. Check the actual time in your slicer. The measured dimensions are from photos, so check physical fit before making a final print.
