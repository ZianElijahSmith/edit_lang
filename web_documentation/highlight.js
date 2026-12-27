// Gives the edit code on these pages its colors. The pages read fine without it.
(function () {
  "use strict";
  var keywords = "def defmodule do end if unless else cond case when while break return once for in try rescue " +
    "continue func lambda alter bake import and or not true false nil";
  var rules = [
    ["c", /#[^\n]*/y],                                              // a comment
    ["s", /"""[\s\S]*?"""|"(?:\\[\s\S]|#\{(?:[^{}"]|"[^"]*"|\{[^}]*\})*\}|[^"\\])*"/y],   // a text, with #{...} in it
    ["s", /~r(?:\/(?:\\.|[^\/\\\n])*\/|"(?:\\.|[^"\\\n])*"|\|(?:\\.|[^|\\\n])*\|)/y],   // a pattern: ~r/[0-9]+/
    ["n", /0x[0-9a-fA-F_]+|0b[01_]+|\d[\d_]*(?:\.\d+)?(?:e[+-]?\d+)?/y],
    ["v", /__\w+__|@[A-Za-z_][\w.]*|:[A-Za-z_]\w*[?!]?/y],          // __file__, @limit, :name
    ["k", new RegExp("(?:" + keywords.split(" ").join("|") + ")(?![\\w?!])", "y")],
    ["", /[A-Za-z_]\w*[?!]?|\s+|::|[\s\S]/y]                        // everything else stays as it is
  ];

  function color(element) {
    var text = element.textContent, place = 0, made = document.createDocumentFragment();
    while (place < text.length) {
      for (var i = 0; i < rules.length; i++) {
        rules[i][1].lastIndex = place;
        var found = rules[i][1].exec(text);
        if (!found) continue;
        if (rules[i][0]) {
          var span = document.createElement("span");
          span.className = rules[i][0];
          span.textContent = found[0];
          made.appendChild(span);
        } else {
          made.appendChild(document.createTextNode(found[0]));
        }
        place += found[0].length;
        break;
      }
    }
    element.textContent = "";
    element.appendChild(made);
  }

  document.querySelectorAll("pre code.edit, pre.session code:not(.sh)").forEach(color);

  // On a phone the list of chapters starts closed.
  if (window.matchMedia("(max-width: 56rem)").matches) document.querySelector(".side details").open = false;
})();
