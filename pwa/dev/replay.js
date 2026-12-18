// Dev aid: open index.html?replay to drive the dashboard with a synthetic
// Flipper session (no hardware, no Bluetooth). Lines go through the same
// parseLine -> FlipperModel -> render path as a real link.
"use strict";
(function () {
  const names = ["CoffeeShop-Guest", "NETGEAR63", "Linksys-2G", "xfinitywifi", "DIRECT-roku-551", "Pixel_7310",
    "ATT8hT9", "MySpectrumWiFi2c", "TP-Link_4F2A", "HP-Print-4C", "eero", "Verizon_9KQ7", "Home-Router", "Fleet-Van-07"];
  const lines = ["H,1,Demo", "S,scanning,0,0"];
  names.forEach((n, i) => {
    const rssi = -45 - ((i * 7) % 42);
    const flags = n === "Fleet-Van-07" ? "W" : n === "Home-Router" ? "M" : "";
    const rule = flags === "W" ? "255,W" : "0," + flags;
    const label = flags === "W" ? "Watched" : "";
    lines.push(`D,${i},A,,${rssi},${1 + (i * 5) % 11},${rule},${n},${label},,WPA2`);
  });
  lines.push("D,20,A,b4:1e:52:aa:10:01,-58,11,7,,Flock-8492,Flock ALPR,Flock Safety,WPA2");
  lines.push("D,21,S,00:25:df:01:ab:ff,-71,6,3,,CityNet,Axon bodycam,Axon,");
  for (let i = 0; i < 18; i++) {
    const mac = "3c:5a:b4:" + [i, i * 7, i * 13].map(v => (v & 255).toString(16).padStart(2, "0")).join(":");
    lines.push(`D,${30 + i},S,${mac},,,0,,${names[i % names.length]},,,`);
  }
  lines.push("S,scanning,34,2");
  let t = 0;
  const tr = { name: "FlipCop Demo", send: l => { console.log("[replay] ->", l); return Promise.resolve(); }, disconnect() {} };
  F.transport = tr;
  onFlipperState("linked");
  for (const l of lines) setTimeout(() => onFlipperMessage(PhoneLink.parseLine(l)), (t += 15));
  setTimeout(() => onFlipperMessage(PhoneLink.parseLine("A,20,Flock ALPR: Flock-8492")), t + 400);
  setTimeout(() => onFlipperMessage(PhoneLink.parseLine("A,21,Axon bodycam: 00:25:df:01:ab:ff")), t + 200);
})();
