// (Ed10 V9) Checks where things are: each .case holds a .box; data-want is
// "x,y,w,h; ..." for the box's children, from the box's own top left corner
// (? = any), or "row" (side by side, close together) for data-of's elements.
[].forEach.call(document.querySelectorAll(".case"), function (c) {
  var box = c.querySelector(".box"), o = box.getBoundingClientRect(), want = c.getAttribute("data-want"), saw = [], ok = true;
  var kids = c.getAttribute("data-of") ? box.querySelectorAll(c.getAttribute("data-of")) : box.children;
  var rects = [].map.call(kids, function (k) { var r = k.getBoundingClientRect(); return [r.left - o.left, r.top - o.top, r.width, r.height].map(Math.round); });
  if (want === "row") {
    for (var i = 1; i < rects.length; i++) if (rects[i][1] !== rects[0][1] || rects[i][0] < rects[i - 1][0] + rects[i - 1][2] || rects[i][0] > rects[i - 1][0] + rects[i - 1][2] + 24) ok = false;
    saw = rects.map(String);
  } else want.split(";").forEach(function (w, i) {
    var a = w.trim().split(","), r = rects[i] || [];
    a.forEach(function (v, k) { if (v !== "?" && Math.abs(+v - r[k]) > 1) ok = false; });
    saw.push(r.join(","));
  });
  var p = c.querySelector("p");
  p.className = ok ? "ok" : "bad";
  if (!ok) p.textContent += "  IS " + saw.join("; ") + "  SHOULD BE " + want;
});
