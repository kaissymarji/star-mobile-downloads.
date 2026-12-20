// ESP32-S3 terminal-carrier bench organizer, revision B (photo-based).
// Open tray for the user's screw-terminal ESP32 carrier, one FRAM breakout,
// and one SN65HVD230 CAN board. No display pocket.
//
// All dimensions are in millimetres. The carrier outline and four mounting
// holes are ESTIMATES from the supplied photos, not measured dimensions.
// Mounting slots and optional foam tape tolerate small differences. Measure
// the carrier before relying on the screw slots for a final print.
//
// Print open side up, directly on the bed; no supports. PETG is recommended.

$fn = 48;
tray_length = 170;
tray_width = 116;
floor_thickness = 3.2;
rim_height = 11;
rim_wall = 2.8;
corner_radius = 5;
show_layout = false; // Set true for a visual mockup; keep false for printing.

// Photo-estimated carrier outside: roughly 65 x 80 mm. The four 13-mm-long
// mounting slots are intentionally generous along its long axis.
carrier_x = 15;
carrier_y = 13;
carrier_width = 68;
carrier_length = 83;
mount_x_left = 31;
mount_x_right = 70;
mount_y_top = 20;
mount_y_bottom = 84;

module rounded_plate_2d(l,w,r) {
    hull() for (x=[r,l-r], y=[r,w-r])
        translate([x,y]) circle(r=r);
}

module slot(x,y,sx,sy,depth=floor_thickness+0.8) {
    translate([x-sx/2,y-sy/2,-0.4]) cube([sx,sy,depth]);
}

module label(t,x,y,s=4.3) {
    translate([x,y,floor_thickness-0.05])
        linear_extrude(height=0.7)
            text(t,size=s,font="Arial:style=Bold");
}

module main_support(x,y) {
    // Riser under a mounting hole, with a through-slot cut below.
    translate([x-7,y-9,floor_thickness]) cube([14,18,4.5]);
}

module small_support(x,y) {
    translate([x,y,floor_thickness]) cube([7,6,3]);
}

module body() {
    union() {
        linear_extrude(height=floor_thickness)
            rounded_plate_2d(tray_length,tray_width,corner_radius);
        translate([0,0,floor_thickness])
            linear_extrude(height=rim_height)
                difference() {
                    rounded_plate_2d(tray_length,tray_width,corner_radius);
                    translate([rim_wall,rim_wall])
                        rounded_plate_2d(tray_length-2*rim_wall,
                                         tray_width-2*rim_wall,
                                         corner_radius-rim_wall);
                }

        // Four padded/slotted mounting areas for the expansion carrier.
        for (x=[mount_x_left,mount_x_right],
             y=[mount_y_top,mount_y_bottom])
            main_support(x,y);

        // Shallow corner guides stop the carrier from sliding sideways.
        // They do not cover screw terminals or either USB-C connector.
        for (x=[carrier_x-2,carrier_x+carrier_width],
             y=[carrier_y-2,carrier_y+carrier_length])
            translate([x,y,floor_thickness]) cube([2,8,5]);
        for (x=[carrier_x-2,carrier_x+carrier_width-6],
             y=[carrier_y-2,carrier_y+carrier_length+4])
            translate([x,y,floor_thickness]) cube([8,2,5]);

        // Breakout supports; a short foam strip or 2.5-mm tie holds each one.
        for (x=[110,145], y=[22,43]) small_support(x,y);
        for (x=[110,145], y=[65,88]) small_support(x,y);

        // Jumper-wire comb beside the right terminal row. The gaps accept
        // individual Dupont wires and keep the leads off the screw heads.
        for (y=[24:6:48])
            translate([96,y,floor_thickness]) cube([6,2.2,7]);
        for (y=[65:6:89])
            translate([96,y,floor_thickness]) cube([6,2.2,7]);

        label("ESP CARRIER",14,103,4.5);
        label("FRAM",114,52,4.5);
        label("CAN",117,98,4.5);
    }
}

difference() {
    body();

    // Both USB-C ports at the front of the mounted ESP remain reachable.
    translate([23,tray_width-rim_wall-0.5,floor_thickness-0.1])
        cube([65,rim_wall+1.5,rim_height+0.3]);
    // Existing external leads can leave either side without crossing the PCB.
    translate([-1,30,floor_thickness-0.1])
        cube([rim_wall+2,48,rim_height+0.3]);
    translate([tray_length-rim_wall-1,60,floor_thickness-0.1])
        cube([rim_wall+2,40,rim_height+0.3]);

    // Through-slots for optional M3 screws through the carrier's own holes.
    // Use washers and nuts, or mount the carrier with removable foam tape.
    for (x=[mount_x_left,mount_x_right],
         y=[mount_y_top,mount_y_bottom])
        slot(x,y,6.5,16,floor_thickness+4.5+0.8);

    // Tie slots for the loose FRAM and CAN boards.
    for (x=[121,139]) {
        slot(x,15,3.4,7);
        slot(x,54,3.4,7);
        slot(x,58,3.4,7);
        slot(x,99,3.4,7);
    }

    // Strain relief for the departing CAN harness near the side opening.
    slot(158,68,3.4,8);
    slot(158,86,3.4,8);

    // Optional bench fixing holes.
    for (x=[8,tray_length-8], y=[8,tray_width-8])
        translate([x,y,-0.4]) cylinder(h=floor_thickness+0.8,d=4.4);
}

// Transparent sizing guides are visible only in a preview with
// -D show_layout=true. They are not part of the exported STL by default.
if (show_layout) {
    color([0.05,0.25,0.38,0.58])
        translate([carrier_x,carrier_y,floor_thickness+4.5])
            cube([carrier_width,carrier_length,1.6]);
    color([0.08,0.55,0.38,0.68])
        translate([111,25,floor_thickness+3]) cube([28,20,1.6]);
    color([0.14,0.32,0.65,0.68])
        translate([111,68,floor_thickness+3]) cube([30,17,1.6]);
}
