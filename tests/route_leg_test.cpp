// Which leg of a route the detail card shows (src/route_leg.h). Guards against the wrong
// routes of #7 and #22: a reused or stale flight number's stored route was shown no matter
// where the plane was.
#include "route_leg.h"

#include <assert.h>
#include <stdio.h>

static const RoutePoint ALC = {38.2822, -0.5582}, MAD = {40.4719, -3.5626},
                        AMS = {52.3086, 4.7639}, SVQ = {37.4180, -5.8931}, PMI = {39.5517, 2.7388},
                        LHR = {51.4706, -0.4619}, TFS = {28.0445, -16.5725}, IST = {41.2753, 28.7519},
                        DEN = {39.8617, -104.6731}, PHX = {33.4343, -112.0116}, LAS = {36.0840, -115.1537};

static RoutePlane parked(double lat, double lon) { return {lat, lon, NAN, true, NAN, NAN}; }
static RoutePlane flying(double lat, double lon, float altFt, float vrateFpm, float trackDeg) {
    return {lat, lon, altFt, false, vrateFpm, trackDeg};
}

int main() {
    const RoutePoint alcMadAms[] = {ALC, MAD, AMS};

    // --- parked: the leg that departs the airport the plane is at ---
    assert(route_pick_leg(alcMadAms, 3, parked(38.2840, -0.5600)) == 0);   // at ALC: ALC->MAD
    assert(route_pick_leg(alcMadAms, 3, parked(40.4740, -3.5600)) == 1);   // at the stop MAD: MAD->AMS
    assert(route_pick_leg(alcMadAms, 3, parked(52.3100, 4.7700)) == 1);    // at AMS, the last stop: arrived
    // parked where its stored route never goes (stored as LHR-AMS, sitting at Valencia)
    const RoutePoint lhrAms[] = {LHR, AMS};
    assert(route_pick_leg(lhrAms, 2, parked(39.4900, -0.4800)) == -1);

    // --- low and climbing: near the airport it climbs out of ---
    const RoutePoint alcAms[] = {ALC, AMS}, svqPmi[] = {SVQ, PMI};
    const RoutePlane outOfAlc = flying(38.38, -0.52, 3400, 2300, 20);       // minutes after takeoff
    assert(route_pick_leg(alcAms, 2, outOfAlc) == 0);
    // a stale route whose line passes 48 km from the plane still does not fit a plane climbing out of ALC
    assert(route_pick_leg(svqPmi, 2, outOfAlc) == -1);

    // --- low near a stop: the vertical rate tells arriving from departing ---
    assert(route_pick_leg(alcMadAms, 3, flying(40.29, -3.30, 6000, -1500, 312)) == 0);  // descending into MAD
    assert(route_pick_leg(alcMadAms, 3, flying(40.29, -3.30, 6000, 2000, 312)) == 1);   // climbing out of MAD
    // level near a stop: both legs fit, the one whose line it is closer to wins
    assert(route_pick_leg(alcMadAms, 3, flying(40.29, -3.30, 6000, 0, 312)) == 0);     // ALC side of MAD
    assert(route_pick_leg(alcMadAms, 3, flying(40.72, -3.42, 6000, 0, 23)) == 1);      // AMS side of MAD

    // --- cruising far off a stored leg: a stale route ---
    const RoutePoint phxLas[] = {PHX, LAS}, tfsIst[] = {TFS, IST};
    const RoutePlane overVlc = flying(39.55, -0.30, 35000, 0, 40);
    assert(route_pick_leg(lhrAms, 2, overVlc) == -1);
    assert(route_pick_leg(phxLas, 2, overVlc) == -1);
    // the tolerance must not grow with leg length: TFS-IST passes 427 km from Valencia
    assert(route_pick_leg(tfsIst, 2, flying(39.55, -0.30, 37000, 0, 60)) == -1);

    // --- cruising mid-route: the leg the plane is on ---
    assert(route_pick_leg(alcMadAms, 3, flying(46.46, 0.15, 37000, 0, 25)) == 1);     // over France
    assert(route_pick_leg(alcMadAms, 3, flying(46.46, 0.15, NAN, NAN, NAN)) == 1);    // position alone
    // not at the leg's start yet: 150 km short of ALC, cruising toward AMS
    assert(route_pick_leg(alcAms, 2, flying(36.97, -0.94, 35000, 0, 13)) == -1);

    // --- the same line flown out and back (PHX-DEN-PHX): the track decides ---
    const RoutePoint turn[] = {PHX, DEN, PHX};
    assert(route_pick_leg(turn, 3, flying(36.70, -108.50, 30000, 0, 42)) == 0);       // toward DEN
    assert(route_pick_leg(turn, 3, flying(36.70, -108.50, 30000, 0, 222)) == 1);      // toward PHX

    // --- degenerate input ---
    assert(route_pick_leg(alcMadAms, 1, parked(38.2840, -0.5600)) == -1);
    assert(route_pick_leg(nullptr, 3, parked(38.2840, -0.5600)) == -1);
    const RoutePoint sameTwice[] = {ALC, ALC};
    assert(route_pick_leg(sameTwice, 2, flying(38.35, -0.48, 20000, 0, 225)) == -1);   // heading for it

    printf("  route_pick_leg: all cases pass\n");
    return 0;
}
