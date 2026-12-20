// Fast lift-off cover for ESP32S3_Dual_CAN_Open_Tray.stl.
// Printed upside down: the vented roof is flat on the bed, skirt points up.
// Flip over to assemble. No supports, hinges, screws or magnets.
// All dimensions in millimetres. The measured carrier's USB end is high Y.

tray_w = 118.0;           // tray without the OBD clip projecting to X=133.6
tray_l = 88.0;
fit_gap = 0.55;           // skirt inside face to outside tray rail, each side
wall_t = 1.2;            // three 0.4 mm extrusion lines; fastest sturdy option
roof_t = 1.2;
roof_inner_z = 26.0;     // assembled clearance from tray underside to roof

// Keep connectors accessible with the lid on. The right-side gap also lets
// the cover lift straight up without removing the OBD cable from its clip.
usb_open_to_x = 81.6;    // no high-Y end wall over the two ESP USB-C ports
obd_gap_y0 = 31.5;      // clears lower tie ear beginning at Y=32.5
obd_gap_y1 = 76.5;      // clears upper tie ear ending at Y=75.5

vent_windows = true;    // leave false for a solid dust roof (slower print)
side_notches = true;    // opens lower skirt sections; still one-piece
soft_detents = true;    // two tiny PETG friction bumps; set false for gravity lid
detent_interference = 0.18; // lip reaches 0.18 mm onto tray outer rail
assembly_preview = false;
cover_lift = 0;          // preview only: 10 mm shows lift-off assembly

outer_x0 = -fit_gap-wall_t;
outer_y0 = -fit_gap-wall_t;
outer_x1 = tray_w+fit_gap+wall_t;
outer_y1 = tray_l+fit_gap+wall_t;
outer_w = outer_x1-outer_x0;
outer_l = outer_y1-outer_y0;
cover_h = roof_inner_z+roof_t;

assert(fit_gap >= 0.25 && fit_gap <= 1.2);
assert(roof_inner_z >= 25.0,
       "The measured electronics need at least 25 mm roof clearance.");
assert(obd_gap_y0 <= 32 && obd_gap_y1 >= 76,
       "The CAN-side opening must clear the OBD clip and both tie ears.");
assert(detent_interference >= 0 && detent_interference <= 0.35);

module cuboid(x,y,z,sx,sy,sz) {
    translate([x,y,z]) cube([sx,sy,sz]);
}

module roof() {
    difference() {
        cuboid(outer_x0,outer_y0,roof_inner_z,
               outer_w,outer_l,roof_t);
        if (vent_windows) {
            // Three big carrier openings and two CAN openings: short bridges
            // remain over the electronics, but every roof cut prints on bed.
            for (yy=[10,34,58])
                cuboid(12,yy,roof_inner_z-0.2,
                       55,17,roof_t+0.4);
            for (yy=[8,55])
                cuboid(87,yy,roof_inner_z-0.2,
                       25,20,roof_t+0.4);
        }
    }
}

module skirt() {
    difference() {
        union() {
            // The two long rails register over the tray's outside edges.
            cuboid(outer_x0,outer_y0,0,wall_t,outer_l,cover_h);
            cuboid(outer_x1-wall_t,outer_y0,0,
                   wall_t,obd_gap_y0-outer_y0,cover_h);
            cuboid(outer_x1-wall_t,obd_gap_y1,0,
                   wall_t,outer_y1-obd_gap_y1,cover_h);

            // The front is a hand grip. The rear wall covers only the CAN
            // corner; both USB-C ports face the fully open carrier end.
            cuboid(outer_x0,outer_y0,0,outer_w,wall_t,cover_h);
            cuboid(usb_open_to_x,outer_y1-wall_t,0,
                   outer_x1-usb_open_to_x,wall_t,cover_h);
        }

        if (side_notches) {
            // These are open at the assembled lower rim, so printing the
            // roof-down hood never bridges over an unsupported wall hole.
            for (xx=[17,51,86])
                cuboid(xx,outer_y0-0.2,-0.2,
                       22,wall_t+0.4,12.2);
            for (yy=[13,48])
                cuboid(outer_x0-0.2,yy,-0.2,
                       wall_t+0.4,20,12.2);
        }

        // Finger notch in the front lower rim for an easy upward lift.
        cuboid(53,outer_y0-0.2,-0.2,
               15,wall_t+0.4,17.2);
    }
}

module soft_retention() {
    if (soft_detents) {
        // Only two short ramps touch the 2 mm base rails. PETG skirts flex
        // slightly; lift at the front notch to open. Printed roof-down,
        // these 45-ish degree ramps build without any support material.
        translate([0,47,0]) rotate([90,0,0])
            linear_extrude(height=5)
                polygon([[-fit_gap-0.12,0.2],
                         [detent_interference,1.35],
                         [-fit_gap-0.12,2.5]]);
        translate([0,22,0]) rotate([90,0,0])
            linear_extrude(height=5)
                polygon([[tray_w+fit_gap+0.12,0.2],
                         [tray_w-detent_interference,1.35],
                         [tray_w+fit_gap+0.12,2.5]]);
    }
}

module assembled_cover() {
    union() {
        roof();
        skirt();
        soft_retention();
    }
}

if (assembly_preview) {
    color([0.88,0.88,0.88,0.55])
        translate([0,0,cover_lift]) assembled_cover();
    color([0.85,0.65,0.04])
        import("ESP32S3_Dual_CAN_Open_Tray.stl");
} else {
    // Turn the cover upside down for a flat, support-free roof-down print.
    translate([-outer_x0,outer_y1,cover_h])
        rotate([180,0,0]) assembled_cover();
}

echo(str("COVER FOOTPRINT ",outer_w," x ",outer_l,
         " x ",cover_h," mm. Roof inner assembled Z=",roof_inner_z));
