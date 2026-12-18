"use strict";

// A dialect for the image tool's own gate (tools/check-image.sh): one function always, one only in a build that
// has the test-only option named in image-option.manifest.
function Always(a) {
  return %ToObject(a);
}

function OnlyWithTheOption(a) {
  return %ToLength(a);
}
