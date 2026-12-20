// ESP32-S3 + dual CAN transceiver open bench tray, ruler-photo revision.
// Print flat, open side up. No supports or bridging required.
// Carrier and CAN PCB outlines are measured from ruler photos. Verify fit
// with a small print before committing to a long production print.
// Dimensions are millimetres.

// ---- Board envelopes: change these first after measuring ----
carrier_w = 69.8;           // measured shorter outside edge
carrier_l = 80.0;           // measured longer outside edge; USB at high Y
can_w = 11.2;               // each narrow CAN transceiver PCB
can_l = 28.3;               // header and screw terminal ends remain open
can_count = 2;              // two separate transceiver bays by default
can_gap = 6.0;              // clear board-to-board gap; guide pads fit here
fram_w = 28;                // optional FRAM breakout
fram_l = 20;
include_fram = false;       // fastest default tray; set true for FRAM variant
fit_clearance = 0.8;        // on each side of each board
can_y_offset = 13;          // from the carrier pocket's front edge
fram_y_offset = 49;

// ---- Print / retention parameters ----
base_t = 2.0;               // low structural frame, no solid floor
edge_w = 3.2;
rib_w = 4.0;
breakout_rib_w = 8.0;       // wide enough for a 3.2 mm zip-tie slot
lane_gap = 11.0;            // room for leads from side screw terminals
carrier_guide_h = 5.2;
long_side_guides = false;   // screw terminal edges stay fully exposed
breakout_guide_h = 4.0;
comb_h = 6.0;
comb_tooth = 2.4;
comb_pitch = 4.5;           // 2.1 mm clear slots grip insulated jumper leads
cable_anchors = true;      // two exterior slots for thicker cables
cable_anchor_out = 9.0;    // pads project from the CAN-side long edge
cable_anchor_l = 13.0;
cable_clip = true;         // snap cradle for the measured 7.2 mm OBD cable
clip_inner_w = 8.2;       // 0.5 mm clearance on each side of that cable
clip_mouth_w = 6.8;       // slight PETG snap retention at the open top
clip_wall_t = 2.5;
clip_y0 = 46;             // beyond the CAN board end and wire comb
clip_segment_l = 5.0;    // two short flexible saddles, 5 mm apart
show_layout = false;        // ghost board envelopes for preview only
mount_slots = false;        // use foam tape by default; slots are optional
hole_spacing_x = 41;       // provisional carrier holes, measure before enabling
hole_spacing_y = 69;       // provisional carrier holes, measure before enabling
mount_slot_d = 3.4;        // M3 clearance
mount_slot_l = 7.0;        // adjustment along carrier length

// ---- Derived layout; X runs left to right, USB end is high Y ----
can_pair_w = can_count*can_w + (can_count-1)*can_gap;
lane_w = include_fram ? max(can_pair_w, fram_w) : can_pair_w;
carrier_x = edge_w + fit_clearance;
carrier_y = edge_w + fit_clearance;
spine_x = carrier_x + carrier_w + fit_clearance + lane_gap - rib_w;
lane_x = carrier_x + carrier_w + fit_clearance + lane_gap;
can_x = lane_x + (lane_w-can_pair_w)/2;
function can_board_x(i) = can_x + i*(can_w+can_gap);
can_y = carrier_y + can_y_offset;
fram_x = lane_x + (lane_w-fram_w)/2;
fram_y = carrier_y + fram_y_offset;
tray_x = lane_x + lane_w + fit_clearance + edge_w;
tray_y = max(carrier_y + carrier_l + fit_clearance + edge_w,
             can_y + can_l + fit_clearance + edge_w,
             include_fram ? fram_y + fram_l + fit_clearance + edge_w : 0);
clip_center_x = tray_x+9.0; // exterior right edge, beside CAN transceivers
clip_outer_left = clip_center_x-clip_inner_w/2-clip_wall_t;
clip_inner_left = clip_center_x-clip_inner_w/2;
clip_lip_left = clip_center_x-clip_mouth_w/2;
clip_lip_right = clip_center_x+clip_mouth_w/2;
clip_inner_right = clip_center_x+clip_inner_w/2;
clip_outer_right = clip_center_x+clip_inner_w/2+clip_wall_t;

assert(carrier_w > 25 && carrier_l > 35);
assert(can_w > 10 && can_l > 8);
assert(can_count >= 1 && can_count <= 2);
assert(can_count == 1 || can_gap >= 2*fit_clearance+3.4,
       "Increase CAN bay gap so both guide pairs fit.");
assert(cable_anchor_out >= 8 && cable_anchor_l >= 10);
assert(clip_inner_w > 7.2 && clip_mouth_w >= 6.8 &&
       clip_mouth_w < clip_inner_w);
assert(!include_fram || fram_y >= can_y + can_l + 3,
       "Move FRAM farther from the CAN board.");

module bar(x, y, sx, sy, height=base_t, z=0) {
    translate([x,y,z]) cube([sx,sy,height]);
}

module carrier_rib(y) {
    // The ribs overlap the outside rail and divider for a one-piece mesh.
    bar(0, y-rib_w/2, spine_x+rib_w, rib_w);
}

module breakout_rib(y) {
    bar(spine_x, y-breakout_rib_w/2,
        tray_x-spine_x, breakout_rib_w);
}

module frame() {
    // No top rail across the carrier: both ESP USB sockets remain reachable.
    bar(0,0,tray_x,edge_w);
    bar(0,0,edge_w,tray_y);
    bar(tray_x-edge_w,0,edge_w,tray_y);
    bar(spine_x,0,rib_w,tray_y);
    bar(spine_x,tray_y-edge_w,tray_x-spine_x,edge_w);

    // Three short carrier ribs support adhesive breadboards or foam tape.
    carrier_rib(carrier_y+9);
    carrier_rib(carrier_y+carrier_l/2);
    carrier_rib(carrier_y+carrier_l-9);

    // Paired breakout ribs support each PCB while leaving the underside open.
    breakout_rib(can_y+3.5);
    breakout_rib(can_y+can_l-3.5);
    if (include_fram) {
        breakout_rib(fram_y+3.5);
        breakout_rib(fram_y+fram_l-3.5);
    }
}

module carrier_guides() {
    // The USB end (high Y) and long screw-terminal edges stay open.
    // Optional short side tabs can be enabled for a plain breadboard.
    if (long_side_guides)
        for (yy=[carrier_y+5, carrier_y+carrier_l-15]) {
            bar(carrier_x-2.0,yy,2.0,10,carrier_guide_h,base_t);
            bar(carrier_x+carrier_w,yy,2.0,10,carrier_guide_h,base_t);
        }
    for (xx=[carrier_x+5,carrier_x+carrier_w-15])
        bar(xx,carrier_y-2.0,10,2.0,carrier_guide_h,base_t);
}

module carrier_mount_pads() {
    if (mount_slots)
        for (xx=[carrier_x+carrier_w/2-hole_spacing_x/2,
                 carrier_x+carrier_w/2+hole_spacing_x/2],
             yy=[carrier_y+carrier_l/2-hole_spacing_y/2,
                 carrier_y+carrier_l/2+hole_spacing_y/2])
            bar(xx-4.5,yy-6.5,9,13);
}

module carrier_mount_cuts() {
    if (mount_slots)
        for (xx=[carrier_x+carrier_w/2-hole_spacing_x/2,
                 carrier_x+carrier_w/2+hole_spacing_x/2],
             yy=[carrier_y+carrier_l/2-hole_spacing_y/2,
                 carrier_y+carrier_l/2+hole_spacing_y/2])
            hull()
                for (dy=[-(mount_slot_l-mount_slot_d)/2,
                         (mount_slot_l-mount_slot_d)/2])
                    translate([xx,yy+dy,-0.25])
                        cylinder(h=base_t+0.5,d=mount_slot_d,$fn=24);
}

module breakout_guides(x,y,w,l) {
    // Four low outside corner pads accept a little foam tape or a zip tie.
    // The measured PCB outline has fit_clearance on both long sides.
    for (xx=[x-fit_clearance-1.7,x+w+fit_clearance],
         yy=[y+2,y+l-6])
        bar(xx,yy,1.7,4,breakout_guide_h,base_t);
}

module wire_combs() {
    // Open-top fingers: press one insulated jumper lead into each gap.
    // This uses no overhang and can be printed in PLA or PETG.
    for (i=[0:7])
        bar(spine_x,carrier_y+14+i*comb_pitch,
            rib_w,comb_tooth,comb_h,base_t);
    // CAN harness comb on the outside edge.
    for (i=[0:3])
        bar(tray_x-edge_w,can_y+2+i*comb_pitch,
            edge_w,comb_tooth,comb_h,base_t);
}

module cable_anchor_pads() {
    if (cable_anchors)
        for (yy=[39,69])
            // Broad exterior ears fuse to the CAN-side rail.
            bar(tray_x-edge_w,yy-cable_anchor_l/2,
                cable_anchor_out+edge_w,cable_anchor_l);
}

module cable_anchor_cuts() {
    if (cable_anchors)
        for (yy=[39,69])
            // 3.2 x 5.2 mm slots leave solid material all around.
            bar(tray_x+2.1,yy-2.6,3.2,5.2,
                base_t+0.5,-0.25);
}

module cable_clip_cradle() {
    if (cable_clip) {
        // Flat base ties both open-top saddles to the CAN-side rail.
        bar(tray_x-edge_w,clip_y0,
            clip_outer_right-(tray_x-edge_w),2*clip_segment_l+5);
        for (yy=[clip_y0,clip_y0+clip_segment_l+5]) {
            // Extrude X/Z sections along Y. The 0.7 mm retaining lips
            // rise diagonally, so every layer is supported below.
            translate([0,yy+clip_segment_l,0])
                rotate([90,0,0])
                    linear_extrude(height=clip_segment_l) {
                        polygon([
                            [clip_outer_left,base_t],
                            [clip_inner_left,base_t],
                            [clip_inner_left,7.4],
                            [clip_lip_left,8.6],
                            [clip_lip_left,9.2],
                            [clip_outer_left,9.2]
                        ]);
                        polygon([
                            [clip_inner_right,base_t],
                            [clip_outer_right,base_t],
                            [clip_outer_right,9.2],
                            [clip_lip_right,9.2],
                            [clip_lip_right,8.6],
                            [clip_inner_right,7.4]
                        ]);
                    }
        }
    }
}

module tie_slot(cx,cy) {
    translate([cx-1.6,cy-2.6,-0.25])
        cube([3.2,5.2,base_t+0.5]);
}

module body() {
    union() {
        frame();
        carrier_guides();
        carrier_mount_pads();
        for (i=[0:can_count-1])
            breakout_guides(can_board_x(i),can_y,can_w,can_l);
        if (include_fram)
            breakout_guides(fram_x,fram_y,fram_w,fram_l);
        wire_combs();
        cable_anchor_pads();
        cable_clip_cradle();
    }
}

difference() {
    body();
    carrier_mount_cuts();
    cable_anchor_cuts();
    // Two underside tie paths per breakout. Use 2.5 mm ties if desired.
    // These are in broad support ribs; they do not cross the outside frame.
    for (i=[0:can_count-1]) {
        tie_slot(can_board_x(i)+can_w/2,can_y+3.5);
        tie_slot(can_board_x(i)+can_w/2,can_y+can_l-3.5);
    }
    if (include_fram) {
        tie_slot(fram_x+fram_w/2,fram_y+3.5);
        tie_slot(fram_x+fram_w/2,fram_y+fram_l-3.5);
    }
}

// Ghost outlines show fit in OpenSCAD but are absent from the printed STL.
if (show_layout) {
    %bar(carrier_x,carrier_y,carrier_w,carrier_l,1.6,base_t+0.2);
    for (i=[0:can_count-1])
        %bar(can_board_x(i),can_y,can_w,can_l,1.6,base_t+0.2);
    if (include_fram)
        %bar(fram_x,fram_y,fram_w,fram_l,1.6,base_t+0.2);
}

echo(str("TRAY FOOTPRINT: ", tray_x+
         max(cable_anchors ? cable_anchor_out : 0,
             cable_clip ? clip_outer_right-tray_x : 0),
         " x ", tray_y, " x ",
         max(base_t+max(comb_h,carrier_guide_h),
             cable_clip ? 9.2 : 0), " mm"));
