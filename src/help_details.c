/* The long text behind :help NAME: what a word or function does, an example, and what to look at next.
 * help.c has the short lines, and shows both.
 *
 * tests/run_tests.sh runs every example. What it prints, joined with ", ", has to be the same as the comments behind
 * its lines, joined with ", ". A comment in parentheses is only a remark.
 *
 * This file, help_details.c, is used by help.c. What they use is declared in prompt.h. */
#include "prompt.h"

#include <stddef.h>

const HelpDetail HELP_DETAILS[] = {
    { "def",
      "def makes a function. After its name come the parameters, and then the code: \"do:\" and one "
      "expression, or \"do\", any number of lines, and \"end\". The function gives the value of its last line.\n"
      "A function can have several clauses, one below the other. They are tried from top to bottom, and "
      "the first one whose patterns fit is the one that runs. add with one parameter and add with two are "
      "two different functions.",
      "def add(x, y) do: x + y\n"
      "print(add(2, 3))                    # 5\n"
      "\n"
      "def size(0) do: \"nothing\"\n"
      "def size(n) do\n"
      "  if n > 100 do: return \"a lot\"\n"
      "  \"some\"\n"
      "end\n"
      "print_string(size(0))               # nothing\n"
      "print_string(size(5))               # some\n",
      "when return func alter" },
    { "defmodule",
      "A module is a group of functions with a name of its own, that starts with a capital letter. Inside "
      "it, the functions call each other by their short names. Outside, the module's name goes in front: "
      "Money.add(1, 2), and :Money.add for source, alter and the others that take a name.\n"
      "So two modules can each have an add, and neither gets in the way of the other. An @attribute that "
      "gets its value in the module belongs to it too: outside it's @Money.tax. A module can be inside "
      "another one: Shop.Money.add.\n"
      "A main() in a module runs by itself, in a file without other top-level code.",
      "defmodule Money do\n"
      "  @tax = 20\n"
      "  def tax(x) do: x * @tax / 100\n"
      "  def total(x) do: x + tax(x)\n"
      "end\n"
      "print(Money.total(50))              # 60\n"
      "alter Money.tax(x) do x / 2 end\n"
      "print(Money.total(50))              # 75\n"
      "print(@Money.tax)                   # 20\n",
      "def @ load_file source" },
    { "alter",
      "alter replaces a function while the program runs. It takes the name, the parameters and the new "
      "code, compiles it to machine code right there, and from then on every call runs the new code. A "
      "call that is already running finishes in the old code.\n"
      "It replaces the function with the same name and the same number of parameters, all its clauses at "
      "once. The old version is kept, and revert goes back to it. alter gives the number of the new "
      "version.\n"
      "The new code can't see the variables around the alter. To put one of their values into it, use "
      "bake.",
      "def greet() do: print_string(\"hello\")\n"
      "greet()                             # hello\n"
      "alter greet() do print_string(\"good evening\") end\n"
      "greet()                             # good evening\n"
      "revert(:greet)\n"
      "greet()                             # hello\n",
      "bake rewrite revert versions source" },
    { "bake",
      "bake puts a value into the code that alter builds. bake(fee) works out fee once, at the moment the "
      "alter runs, and writes the result into the new code as a fixed number. If fee is 5, then x + "
      "bake(fee) becomes x + 5.\n"
      "The new function doesn't know the name fee, only the number. So changing fee afterwards changes "
      "nothing in the function. To give it the new value, run the alter again.\n"
      "Without bake, x + fee is an error, because a function doesn't see the variables outside it. bake "
      "only works inside an alter. What's in the parentheses can be any expression: bake(fee * 2).",
      "def price(x) do: x\n"
      "fee = 5\n"
      "alter price(x) do x + bake(fee) end\n"
      "print(price(10))                    # 15\n"
      "\n"
      "# price has the 5 in it, not the variable\n"
      "fee = 100\n"
      "print(price(10))                    # 15\n"
      "\n"
      "# the alter again: now it's 100\n"
      "alter price(x) do x + bake(fee) end\n"
      "print(price(10))                    # 110\n",
      "alter @ source" },
    { "once",
      "The block after once runs one time only, however often the program gets there. After that first "
      "time, the code rewrites itself so that it jumps over the block. That costs nothing: there's no "
      "variable that has to be looked at each time.\n"
      "Leaving the block with break or return counts as that one time.",
      "def visit() do\n"
      "  once do\n"
      "    print_string(\"welcome\")\n"
      "  end\n"
      "  print_string(\"hello\")\n"
      "end\n"
      "visit()                             # welcome, hello\n"
      "visit()                             # hello\n",
      "alter @" },
    { "if",
      "if runs the first part when its condition is true, and otherwise the part after else. 0 (which is "
      "also false and nil) counts as false, and every other number as true.\n"
      "if gives a value: that of the last line that ran. Without an else, and when the condition is false, "
      "it gives 0. The short form is on one line, with \"do:\" and \"else:\", and has no end.",
      "score = 95\n"
      "if score >= 90 do\n"
      "  print_string(\"top\")               # top\n"
      "else\n"
      "  print_string(\"keep going\")\n"
      "end\n"
      "grade = if score >= 90 do: 1 else: 2\n"
      "print(grade)                        # 1\n",
      "else unless cond case" },
    { "unless",
      "unless is \"if not\": it runs its part when the condition is false. It can have an else as well. Use "
      "it when that reads better than if not.",
      "money = 0\n"
      "unless money > 0 do\n"
      "  print_string(\"no money\")          # no money\n"
      "end\n"
      "unless money == 5 do: print(5 - money)  # 5\n",
      "if not" },
    { "else",
      "The other part of an if or an unless: it runs when the first part doesn't. In the short form it's "
      "written \"else:\", without a comma before it. For more than two choices, cond or case is easier to "
      "read.",
      "n = 7\n"
      "print_string(if n % 2 == 0 do: \"even\" else: \"odd\")  # odd\n",
      "if unless cond" },
    { "cond",
      "cond goes through its lines from top to bottom. Each has a condition, an arrow, and what to do. The "
      "first one whose condition is true runs, and the rest are skipped. \"true ->\" as the last line "
      "catches everything that's left.\n"
      "cond gives the value of the line that ran, or 0 if none did. Use cond for different conditions, and "
      "case to compare one value.",
      "def sign(x) do\n"
      "  cond do\n"
      "    x < 0 -> \"below zero\"\n"
      "    x == 0 -> \"zero\"\n"
      "    true -> \"above zero\"\n"
      "  end\n"
      "end\n"
      "print_string(sign(-5))              # below zero\n"
      "print_string(sign(8))               # above zero\n",
      "if case" },
    { "case",
      "case compares one value with patterns, from top to bottom, and runs the first one that fits. A "
      "pattern can be a number, a text (compared letter by letter), a name (fits anything, and holds it "
      "from there on), <<...>> for the bytes of a binary, or _ (fits anything, and isn't kept).\n"
      "\"when\" adds a condition to a pattern. If nothing fits, case gives 0.",
      "def answer(word) do\n"
      "  case word do\n"
      "    \"yes\" -> 1\n"
      "    \"no\" -> 0\n"
      "    other when string_length(other) > 5 -> -2\n"
      "    _ -> -1\n"
      "  end\n"
      "end\n"
      "print(answer(\"yes\"))                # 1\n"
      "print(answer(\"perhaps\"))            # -2\n"
      "print(answer(\"hm\"))                 # -1\n",
      "_ when cond <<" },
    { "_",
      "_ is the pattern that fits everything and isn't kept. Use it for the last line of a case, for a "
      "parameter you don't need, or for a part of a binary you want to skip.",
      "def second(_, x) do: x\n"
      "print(second(1, 2))                 # 2\n"
      "print(case 9 do 1 -> 10; _ -> 20 end)  # 20\n"
      "for _ in range(2) do: print_string(\"hey\")  # hey, hey\n",
      "case def for" },
    { "when",
      "when adds a condition to a pattern: in a def, in a func, and in a line of a case. That clause only "
      "runs if its patterns fit and the condition is true. Otherwise the next one is tried.",
      "def kind(n) when n < 0 do: \"negative\"\n"
      "def kind(n) when n > 1000 do: \"big\"\n"
      "def kind(_) do: \"normal\"\n"
      "print_string(kind(-3))              # negative\n"
      "print_string(kind(5000))            # big\n"
      "print_string(kind(7))               # normal\n",
      "def case func" },
    { "while",
      "while repeats its block as long as the condition is true. The condition is looked at before each "
      "round, so the block may not run at all. Something in the block has to change the condition, or it "
      "goes on forever (Ctrl+C stops it).\n"
      "break leaves the loop, and continue skips the rest of one round. To count, or to go through a list, "
      "for is shorter.",
      "n = 100\n"
      "steps = 0\n"
      "while n > 1 do\n"
      "  n = n / 2\n"
      "  steps = steps + 1\n"
      "end\n"
      "print(steps)                        # 6\n",
      "break continue for" },
    { "for",
      "for runs its block once for each item of a list, and the name after for is that item. With range it "
      "counts: for i in range(5) is 0, 1, 2, 3 and 4, and makes no list, so range can be as big as you "
      "like.\n"
      "With two names it goes through a map: for key, value in map. For a list, the two are the position "
      "and the item. One name and a map gives the keys. The names are yours to choose, and _ is for one you don't need.\n"
      "break leaves the loop, and continue goes on with the next item.",
      "for name in [\"Ada\", \"Mel\"] do\n"
      "  print_string(\"hi #{name}\")        # hi Ada, hi Mel\n"
      "end\n"
      "\n"
      "def total(numbers) do\n"
      "  sum = 0\n"
      "  for each in numbers do\n"
      "    sum += each\n"
      "  end\n"
      "  return sum\n"
      "end\n"
      "print(total([1, 2, 3]))             # 6\n"
      "print(total(range(1, 11)))          # 55\n"
      "\n"
      "for name, age in %{\"Ada\" => 36} do\n"
      "  print_string(\"#{name} is #{age}\")   # Ada is 36\n"
      "end\n",
      "range in break continue list_reduce map_values" },
    { "in",
      "in stands between the name and the list of a for: \"for x in list\". It has no other use. To ask "
      "whether something is in a list, use list_find, and for a map, map_has.",
      "for x in [10, 20] do: print(x + 1)  # 11, 21\n"
      "print(list_find([10, 20], 20) >= 0)  # 1\n",
      "for list_find map_has" },
    { "break",
      "break leaves the nearest while or for at once. The program goes on after its end. If loops are "
      "inside each other, only the inner one ends. To leave them all, put them in a function and use "
      "return.",
      "for n in range(1, 1000) do\n"
      "  if n * n > 50 do: break\n"
      "end\n"
      "print(n)                            # 8\n",
      "continue return while for" },
    { "continue",
      "continue skips the rest of this round and goes on with the next one: in a while with looking at the "
      "condition, in a for with the next item. In a while, change what the condition needs before the "
      "continue, or it never ends.",
      "for n in range(6) do\n"
      "  if n % 2 == 0 do: continue\n"
      "  print(n)                          # 1, 3, 5\n"
      "end\n",
      "break while for" },
    { "func lambda",
      "func makes a function without a name. It's a value: put it in a variable, give it to another "
      "function, or give it back from one. Its form is: func, the parameters, ->, the code, end. lambda is "
      "another word for exactly the same.\n"
      "Call it with a dot: f.(5). Without the dot, f(5) would look for a function named f.\n"
      "A func can use the variables around it. It gets a copy of their values at the moment it's made, so "
      "changing them later doesn't change the func. Such a func is new memory, and free(f) gives it back. "
      "A func that uses no outside variables is only code and costs nothing.",
      "double = func x -> x * 2 end\n"
      "print(double.(21))                  # 42\n"
      "\n"
      "n = 10\n"
      "add_n = lambda x -> x + n end\n"
      "n = 1000\n"
      "print(add_n.(1))                    # 11\n"
      "free(add_n)\n"
      "\n"
      "print_value(list_map([1, 2, 3], func x -> x * x end))  # [1, 4, 9]\n",
      "list_map list_filter list_sort def code_address" },
    { "try rescue",
      "try runs its first part. If an error happens there, also in a function that it calls, the rest of "
      "that part is skipped, and the part after rescue runs. Without an error, the rescue is skipped.\n"
      "The name after rescue holds the message as a text. You can leave it out. try gives the value of the "
      "part that ran to its end. What was changed before the error stays changed.\n"
      "Your own errors come from raise. Ctrl+C isn't an error, so a rescue doesn't stop it. The short form "
      "is: try do: x rescue: y.",
      "def half(n) do\n"
      "  if n % 2 == 1 do: raise(\"#{n} is odd\")\n"
      "  n / 2\n"
      "end\n"
      "try do\n"
      "  print(half(8))                    # 4\n"
      "  print(half(7))\n"
      "rescue problem\n"
      "  print_string(\"sorry: \" <> string_slice(problem, 0, 8))  # sorry: 7 is odd\n"
      "end\n"
      "print(try do: load_word(8) rescue: -1)  # -1\n",
      "raise __debug__" },
    { "return",
      "return leaves the function at once and gives this value to the caller. It works from inside if, "
      "while, for and try too. \"return\" alone gives 0. At the end of a function you don't need it: the "
      "last line is the value already.",
      "def find_a(text) do\n"
      "  for i in range(string_length(text)) do\n"
      "    if string_byte(text, i) == 97 do: return i\n"
      "  end\n"
      "  -1\n"
      "end\n"
      "print(find_a(\"banana\"))             # 1\n"
      "print(find_a(\"xyz\"))                # -1\n",
      "def break exit" },
    { "do",
      "do starts a block: the code that belongs to a def, if, unless, cond, case, while, for, try, once or "
      "alter. The block goes on until its end. With a colon, \"do:\" takes one expression and has no end. "
      "There's no comma before it.",
      "def twice(x) do: x * 2\n"
      "def thrice(x) do\n"
      "  x * 3\n"
      "end\n"
      "print(twice(5) + thrice(5))         # 25\n",
      "end def" },
    { "end",
      "end finishes a block that began with do, or a func. Each do needs its own end. \"do:\" with a colon "
      "has none. At the prompt, a new line is only a new line until every block has its end, and then "
      "Enter runs it all.",
      "if 5 > 3 do\n"
      "  if 2 > 1 do\n"
      "    print_string(\"both\")            # both\n"
      "  end\n"
      "end\n",
      "do func" },
    { "and &&",
      "\"a and b\" is true when both sides are true. If the left side is false, the right side isn't worked "
      "out at all, so you can check something first and use it after. && is the same.\n"
      "It gives one of the two values and not always 1: a if a is 0, and otherwise b.",
      "list = [5]\n"
      "if list_length(list) > 0 and list_get(list, 0) == 5 do: print(1)  # 1\n"
      "print(3 and 8)                      # 8\n"
      "print(0 and 8)                      # 0\n",
      "or not &" },
    { "or ||",
      "\"a or b\" is true when at least one side is true. If the left side is true, the right side isn't "
      "worked out. || is the same.\n"
      "It gives a if a isn't 0, and otherwise b. That's handy for a value to fall back on.",
      "print(1 > 2 or 2 > 1)               # 1\n"
      "name = environment(\"NO_SUCH_SETTING\") or \"nobody\"\n"
      "print_string(name)                  # nobody\n",
      "and not |" },
    { "not !",
      "not turns true into false and false into true: not 0 is 1, and not of anything else is 0. ! is the "
      "same. For \"is not equal\", use !=.",
      "print(not true)                     # 0\n"
      "print(not 0)                        # 1\n"
      "if not string_equal(\"a\", \"b\") do: print_string(\"different\")  # different\n",
      "and or unless !=" },
    { "true false nil",
      "Three names for two numbers: true is 1, and false and nil are 0. Comparisons give 1 or 0, too. In a "
      "condition, 0 is false and every other number is true, also the address of an empty text.\n"
      "nil means \"nothing\": it's what argument, environment, read_line and map_get give when there's "
      "nothing.\n"
      "Edit's values are plain 64-bit numbers, so it can't tell 0, false and nil apart.",
      "print(true)                         # 1\n"
      "print(5 > 3)                        # 1\n"
      "print(nil == false)                 # 1\n"
      "if \"\" do: print_string(\"an address isn't 0\")  # an address isn't 0\n",
      "if and or not" },
    { "=",
      "= gives a variable a value. You don't declare it first, and it can get another value whenever you "
      "like. An assignment is a value too, so a = b = 0 sets both.\n"
      "A variable belongs to the function it's in. A function doesn't see the variables of the code "
      "outside it: give them as parameters, or use an @attribute. To compare, use ==.\n"
      "With <<...>> on the left, = takes a binary apart.",
      "x = 5\n"
      "x = x + 1\n"
      "print(x)                            # 6\n"
      "a = b = 3\n"
      "print(a + b)                        # 6\n",
      "== @ <<" },
    { "+= -= *= /= %= <<= >>= >>>= &= |= ^= +.= -.= *.= /.=",
      "x += 5 is short for x = x + 5, and the others do the same with their own operator. The variable has "
      "to have a value already. It works for an @attribute too.\n"
      "For decimals there's a point in it: price +.= 0.5. That's the same rule as for + and +. itself.",
      "x = 10\n"
      "x += 5\n"
      "print(x)                            # 15\n"
      "x *= 2\n"
      "print(x)                            # 30\n"
      "price = 2.5\n"
      "price +.= 0.5\n"
      "print_float(price)                  # 3.0\n"
      "@count = 1\n"
      "@count += 1\n"
      "print(@count)                       # 2\n",
      "= + +." },
    { "@",
      "An @attribute is a value that the whole program shares, also inside functions. Edit keeps it in the "
      "machine code itself, inside the instruction that uses it. Setting it rewrites those bytes, so "
      "reading one is as fast as a fixed number.\n"
      "Until it's set, it's 0. Ordinary variables are better for everything that belongs to one function.",
      "@limit = 10\n"
      "def allowed(x) do: x < @limit\n"
      "print(allowed(12))                  # 0\n"
      "@limit = 20\n"
      "print(allowed(12))                  # 1\n",
      "= bake once" },
    { "# #{ comment",
      "In code, # starts a comment: everything up to the end of the line is for people, and edit skips it.\n"
      "In a text, #{...} puts in the value of what's between the braces: a whole number, and a text "
      "as it is. It can be any expression. For a list or a map, use list_join, and for a number with a point "
      "float_to_string. \\# is a plain #.",
      "# this line does nothing\n"
      "name = \"Ada\"\n"
      "print_string(\"#{name} is #{6 * 6}\")  # Ada is 36\n"
      "print_string(\"a plain \\#{name}\")    # a plain #{name}\n",
      "<> integer_to_string list_join" },
    { "\"\"\"",
      "A text between two \"\"\" can have line ends and quotes in it. The text starts on the line after the "
      "first \"\"\". The spaces that all its lines have in front are left out, so it can stand as far to the "
      "right as the code around it. If the last \"\"\" has a line of its own, the text ends with a line end.\n"
      "#{...} and the escapes like \\n work as in any other text.",
      "name = \"Ada\"\n"
      "letter = \"\"\"\n"
      "  Dear #{name},\n"
      "    you said \"hi\".\n"
      "  \"\"\"\n"
      "write_string(letter)                # Dear Ada,, you said \"hi\".\n"
      "print(string_ends(letter, \"\\n\"))    # 1\n",
      "# <> write_string" },
    { "<>",
      "Joins two texts into a new one. Neither of the two changes. It works for binaries too, 0 bytes "
      "included. The result is new memory: free it when a program makes many of them. A number has to "
      "become a text first, and \"#{x}\" does both at once.",
      "name = \"Mel\" <> \" \" <> \"Kaye\"\n"
      "print_string(name)                  # Mel Kaye\n"
      "print(string_length(name))          # 8\n"
      "free(name)\n",
      "# string_concat list_join" },
    { "+ - * / %",
      "Whole numbers of 64 bits. / leaves out what's behind the point, always toward 0, and % is what's "
      "left over. Dividing by 0 is an error. For numbers with a point there's +. and the others: see :help "
      "+.\n"
      "A result that's too big wraps around, as in the processor. * / % come before + and -, and "
      "parentheses come before everything.\n"
      "A line that ends in an operator goes on in the next one.",
      "print(7 / 2)                        # 3\n"
      "print(7 % 2)                        # 1\n"
      "print(-7 / 2)                       # -3\n"
      "print(2 + 3 * 4)                    # 14\n"
      "print(9223372036854775807 + 1)      # -9223372036854775808\n",
      "+. bits & >>>" },
    { "+. -. *. /. <. <=. >. >=. ==. !=. float decimal",
      "The operators for decimals: numbers with a point, like 3.5 and 1.5e-3 (that's 0.0015). They do the same "
      "as + and the others, and the point says that both sides are decimals.\n"
      "In edit, nothing marks what a word is. 3.5 and 4615063718147915776 are the same 64 bits. The processor "
      "doesn't know it either: it has one instruction to add whole numbers and another for decimals, and by "
      "writing + or +. you pick one. If you mix them up where edit can see it, like 1.5 + 2, it's an error. "
      "With variables it can't see it, and you get a strange number. So don't put whole numbers and decimals "
      "together: integer_to_float(n) makes a decimal of n.\n"
      "print, print_value and #{...} show whole numbers: use print_float and float_to_string. -.x is minus x.\n"
      "Decimals have 15 to 17 digits and are often a tiny bit off: 0.1 +. 0.2 isn't exactly 0.3. So ask "
      "whether two are close, and not whether they're ==. to each other, and count money in cents. Dividing by "
      "0.0 is no error. It gives infinity, or nan (\"not a number\") for 0.0 /. 0.0.",
      "print_float(3.5 +. 4.2)             # 7.7\n"
      "price = 2.5\n"
      "count = 3\n"
      "print_float(price *. integer_to_float(count))  # 7.5\n"
      "print(price >. 2.0)                 # 1\n"
      "print_float(0.1 +. 0.2)             # 0.30000000000000004\n"
      "print_string(\"it costs #{float_to_string(price, 2)}\")  # it costs 2.50\n",
      "print_float float_to_string integer_to_float float_round <<" },
    { "& | ^",
      "They work on the bits of two numbers, one place at a time: & gives 1 where both have a 1, | where "
      "at least one has, and ^ where exactly one has.\n"
      "They are looser than ==, as in C, so write (x & 1) == 1 with the parentheses. For true and false, "
      "use and and or.",
      "print(0b1100 & 0b1010)              # 8\n"
      "print(0b1100 | 0b1010)              # 14\n"
      "print(0b1100 ^ 0b1010)              # 6\n"
      "print((7 & 1) == 1)                 # 1\n",
      "and or bits >>>" },
    { ">>>",
      "Moves all the bits of a number to the right, and puts zeros in on the left. x >>> n is x divided by "
      "2, n times, for a number without a sign. >> does the same, but keeps the sign: a number below 0 "
      "stays below 0. << moves them to the left.\n"
      "Inside <<...>>, a shift to the right needs parentheses.",
      "print(256 >> 4)                     # 16\n"
      "print(-256 >> 4)                    # -16\n"
      "print(-256 >>> 60)                  # 15\n"
      "print(1 << 10)                      # 1024\n",
      "<< bits &" },
    { "== !=",
      "== is 1 when both sides are the same 64-bit number, and != when they aren't. = with one sign gives "
      "a variable a value.\n"
      "A text is the address of its bytes. So == asks whether two texts are at the same place, and not "
      "whether they read the same. For that, use string_equal. Names like :ok can be compared with ==. Two "
      "lists with the same items aren't == either.",
      "print(5 == 5)                       # 1\n"
      "print(5 != 5)                       # 0\n"
      "a = \"hel\" <> \"lo\"\n"
      "print(a == \"hello\")                 # 0\n"
      "print(string_equal(a, \"hello\"))     # 1\n"
      "print(:ok == :ok)                   # 1\n",
      "string_equal = case" },
    { "< <= > >=",
      "They compare two numbers and give 1 or 0. Numbers can be below 0. For a text they'd compare the "
      "addresses, which says nothing about the letters: list_sort puts texts in order.",
      "print(3 < 5)                        # 1\n"
      "print(5 <= 5)                       # 1\n"
      "print(-1 > 0)                       # 0\n"
      "age = 20\n"
      "print(age >= 13 and age <= 19)      # 0\n",
      "== and list_sort" },
    { "<< >> :: binary little big",
      "<<...>> makes a binary: new memory with exactly these bytes. A plain number is one byte. x::16 "
      "takes 16 bits, with the highest byte first (big), and x::16-little has the lowest byte first. "
      "x::32-float and x::64-float write a decimal, as sensors, sound and pictures often have them. A text puts in its letters, and name::binary the bytes of a text or binary in a variable.\n"
      "Unlike a text, a binary can hold 0 bytes, because edit remembers its length. The functions for "
      "texts work on it too. free gives it back.\n"
      "On the left of =, in a case and in the parameters of a function, the same signs take a binary "
      "apart: each name gets its part. See :help signed for that.\n"
      "Between two numbers, << and >> move the bits: 1 << 4 is 16.",
      "x = <<1, 258::16, 5::16-little, \"Hi\">>\n"
      "print_value(x)                      # <<1, 1, 2, 5, 0, 72, 105>>\n"
      "print(string_length(x))             # 7\n"
      "\n"
      "<<first, second::16, rest::binary>> = x\n"
      "print(first)                        # 1\n"
      "print(second)                       # 258\n"
      "print(string_length(rest))          # 4\n"
      "free(rest)\n"
      "free(x)\n",
      "signed string_byte bytes_at load_16 >>>" },
    { "signed size",
      "Two words for taking a binary apart. x::32-float reads a decimal there too. x::16-signed reads a number that can be below 0: the bytes ff "
      "ff are -1 with it, and 65535 without. name::binary-size(n) takes the next n bytes as a new binary. "
      "n can be a number, or a name from further left, which is how most file formats store a length.\n"
      "A number or a \"text\" in the pattern has to be there. rest::binary at the end takes what's left, and "
      "_::binary skips it. If something doesn't fit, it's an error that says what. In case and def the "
      "next clause is tried instead.",
      "<<a::16-signed, b::16>> = <<0xffff::16, 0xffff::16>>\n"
      "print(a)                            # -1\n"
      "print(b)                            # 65535\n"
      "\n"
      "packet = <<\"PK\", 3, \"Ada\", 99>>\n"
      "<<\"PK\", n, name::binary-size(n), _::binary>> = packet\n"
      "print_string(name)                  # Ada\n",
      "<< case bytes_at" },
    { "[ ] []",
      "Square brackets make a list: any number of items, of any kind, also other lists. The first item is "
      "number 0. A list is an address, like a text, and it changes in place: after y = x, both names lead "
      "to the same list.\n"
      "A list is yours to give back. free(x) frees the list, and free_all(x) also the texts and lists in "
      "it.",
      "x = [5, \"two\", [6, 7]]\n"
      "print(list_length(x))               # 3\n"
      "print(list_get(x, 0))               # 5\n"
      "list_add(x, 8)\n"
      "print_value(x)                      # [5, \"two\", [6, 7], 8]\n"
      "free_all(x)\n",
      "list_get list_add for free_all" },
    { "[|]",
      "With [...] on the left, = takes a list apart: each name gets its item, and a number or a text has to "
      "be there. After a | comes a name for the rest: a new list of all the items that are left. Free it "
      "when you're done. Without a |, the list has to have exactly as many items.\n"
      "It works in a case and in the parameters of a function too. There, a list that doesn't fit goes on "
      "to the next clause; after =, it's an error. _ fits anything. A pattern can be in a pattern: [name, "
      "[x, y]].",
      "[a, b] = [1, 2]\n"
      "print(a + b)                        # 3\n"
      "[first | rest] = [5, 6, 7]\n"
      "print_value(rest)                   # [6, 7]\n"
      "def sum([]) do: 0\n"
      "def sum([x | others]) do\n"
      "  total = x + sum(others)\n"
      "  free(others)\n"
      "  total\n"
      "end\n"
      "print(sum([1, 2, 3]))               # 6\n",
      "[ case def list_slice" },
    { "% %{ { } =>",
      "%{\"Ada\" => 36} makes a map: keys, each with a value. Keys can be numbers or texts, and texts are "
      "compared by their letters. % between two numbers is something else: what's left after dividing.\n"
      "A map is an address and changes in place, like a list. It keeps its keys in the order they came.",
      "ages = %{\"Ada\" => 36}\n"
      "print(map_get(ages, \"Ada\"))         # 36\n"
      "map_set(ages, \"Mel\", 40)\n"
      "print_value(ages)                   # %{\"Ada\" => 36, \"Mel\" => 40}\n"
      "print(17 % 5)                       # 2\n"
      "free_all(ages)\n",
      "map_get map_set map_has map_keys" },
    { "|>",
      "Gives the value on the left to the function on the right, as its first argument: x |> f(y) is f(x, "
      "y), and x |> f is f(x). A chain of them reads in the order in which things happen, and not from the "
      "inside out.",
      "def add(x, y) do: x + y\n"
      "print(5 |> add(1) |> add(10))       # 16\n"
      "\"  hi\" |> string_upper |> print_string  #   HI\n",
      "def func" },
    { "main",
      "A function that you make yourself. If a file has only functions and no code outside them, edit_lang "
      "FILE runs main(). In a file with other code, call it yourself. \"if __loaded__ do: main()\" at the "
      "end runs it in a program, but not when you open the file with edit_lang -i FILE to try its "
      "functions.\n"
      "In your shell, edit_lang --build FILE.edit makes a program of a file: see :help build.",
      "def main() do\n"
      "  print_string(\"the program starts here\")\n"
      "end\n"
      "if __loaded__ do: main()\n",
      "build __loaded__ argument exit" },
    { "build --build --target",
      "Not a function: you type it in your shell. It compiles a file to machine code and makes a program that runs by "
      "itself, without edit_lang and without the .edit file.\n"
      "  edit_lang --build hello.edit                 makes ./hello\n"
      "  edit_lang --build hello.edit -o tools/hi     with another name\n"
      "  edit_lang --build hello.edit --target=ARM64  for ARM64, or x86-64\n"
      "Files go in too if load_file or import has their path written out. A mistake stops it. A call of a function that "
      "isn't there is only a warning, because the program could still make that function with rewrite.\n"
      "alter and rewrite work in the program as ever. Its source only goes in if it uses source, inspect_ast, inspect_all, "
      "rename, revert or snapshot. Texts and names of functions can always be read in it.\n"
      "For another processor there has to be an edit_lang for it: README.md, \"Programs for another processor\".",
      "# save this as hello.edit, then in your shell: edit_lang --build hello.edit\n"
      "print_string(\"hello from a program\")  # hello from a program\n",
      "main load_file import __loaded__ __machine__ argument" },
    { "__file__",
      "The path of the file that this code is in, from the root folder on. In a file that load_file runs, "
      "it's that file. At the prompt and with -e it's nil, because there's no file. Use it to find "
      "something that lies next to your program.",
      "if __file__ do\n"
      "  data = string_replace(__file__, \".edit\", \".txt\")\n"
      "  print_string(data)\n"
      "end\n",
      "__pwd__ __line__ load_file" },
    { "__line__",
      "The number of the line it's on, counted from 1. It's for messages, so that you can find the place "
      "they come from.",
      "x = 1\n"
      "print(__line__)                     # 2\n",
      "__function__ __file__ raise" },
    { "__function__",
      "The name of the function it's in, as a text. In code outside a function it's nil. Good for messages "
      "that say where they come from.",
      "def save(n) do\n"
      "  if n < 0 do: raise(__function__ <> \" needs a number from 0 on\")\n"
      "  n\n"
      "end\n"
      "print(string_find(try do: save(-1) rescue: __debug__, \"save\"))  # 12\n",
      "__line__ raise" },
    { "__version__",
      "The version of edit_lang, as a text. \"edit_lang --version\" shows it too.",
      "print(string_contains(__version__, \".\"))  # 1\n",
      "__machine__" },
    { "__machine__",
      "\"x86-64\" or \"ARM64\": the kind of machine code edit_lang makes on this computer. You need it for "
      "code that patches machine code, or that uses the number of a system call: these differ between the "
      "two.",
      "getpid = if string_equal(__machine__, \"x86-64\") do: 39 else: 172\n"
      "print(system_call(getpid, 0, 0, 0, 0, 0) > 0)  # 1\n",
      "system_call inspect_asm __version__" },
    { "__loaded__",
      "true in a program that was started with edit_lang FILE, and in the files it loads. false at the "
      "prompt, and with :load, -i and -e. So a file can run its main() as a program, and only give you its "
      "functions at the prompt.",
      "def main() do: print_string(\"running\")\n"
      "if __loaded__ do: main()\n"
      "print(__loaded__)                   # 0\n",
      "main __file__" },
    { "__pwd__",
      "The folder edit_lang is running in, as a text: the one your shell was in when you started it. A "
      "path without a slash in front, like \"notes.txt\", starts there.",
      "print_string(\"#{string_byte(__pwd__, 0) == 47}\")  # 1\n",
      "__file__ list_folder open" },
    { "__builtins__",
      "A text with every name that edit has itself: the words of the language, its functions, and the "
      "special names, with a space between them. To ask for one name, split it into a list. "
      "string_contains would find \"load\" in load_file as well.\n"
      ":builtins shows the same with an explanation for each.",
      "names = string_split(__builtins__, \" \")\n"
      "print(list_find(names, \"while\") >= 0)  # 1\n"
      "print(list_find(names, \"load\") >= 0)  # 0\n"
      "free_all(names)\n",
      "list_find string_split" },
    { "__debug__",
      "The last error, as a text: at the prompt, what you typed first, and then \"last error: ...\" with the "
      "message. Until an error happens it's nil. An error that a rescue caught counts too.",
      "try do: 1 / 0 rescue: 0\n"
      "print(string_contains(__debug__, \"division by zero\"))  # 1\n",
      "__debug__length__ try raise" },
    { "__debug__length__",
      "How many lines __debug__ keeps: 16 until you set it. If an error is longer, its last lines stay. It "
      "takes a number from 1 to 1000, and it's the only special name that you can give a value.",
      "print(__debug__length__)            # 16\n"
      "__debug__length__ = 40\n"
      "print(__debug__length__)            # 40\n",
      "__debug__" },
    { "address address. .",
      "address.(x, y) calls the function at an address. That is a func, code_address(:f), or a function of "
      "a C library. The dot tells it apart from f(x), which calls a function named f.\n"
      "Edit doesn't check that the number of arguments is right, or that there's a function at the address "
      "at all. An address without code is an error.",
      "def add(x, y) do: x + y\n"
      "f = code_address(:add)\n"
      "print(f.(2, 3))                     # 5\n"
      "print(func x -> x + 1 end.(9))      # 10\n",
      "func code_address library_function" },
    { "atom",
      "A name with a : in front, like :ok or :read, is an atom: a fixed name that stands for itself. Use "
      "atoms for answers, kinds and settings, where a number would say nothing. The same atom is always "
      "the same value, so == works on it, which it doesn't for texts. An atom is also a text, and "
      "print_string shows it.\n"
      ":f is also how you name a function for source, revert, inspect_asm and the like. :f/2 means the one "
      "with two parameters.",
      "def light(:red) do: :stop\n"
      "def light(_) do: :go\n"
      "print(light(:red) == :stop)         # 1\n"
      "print_string(light(:green))         # go\n"
      "print(versions(:light))             # 1\n",
      "== case source %" },
    { "argument",
      "Gives a word from the command line: what stands after the file name when you start the program. "
      "argument(0) is the first. Each one is a text, also when it looks like a number, so use "
      "string_to_integer to calculate with it. Past the last one it's nil.",
      "# edit_lang hello.edit Ada\n"
      "name = argument(0) or \"you\"\n"
      "print_string(\"hello, #{name}\")      # hello, you\n",
      "argument_count string_to_integer __loaded__" },
    { "argument_count",
      "How many words there are after the file name on the command line. The last one is "
      "argument(argument_count() - 1).",
      "for i in range(argument_count()) do\n"
      "  print_string(argument(i))\n"
      "end\n"
      "print(argument_count())             # 0\n",
      "argument range" },
    { "exit",
      "Ends the program right away, from any depth. The number is for whoever started it: 0 says that all "
      "went well, and 1 to 255 that something didn't. In a shell, \"echo $?\" shows it. A rescue doesn't "
      "stop an exit.\n"
      "At the prompt, a function that calls exit only ends itself. exit(0) typed there on its own leaves "
      "edit.",
      "if argument_count() == 0 do\n"
      "  print_string(\"give me a file name\")  # give me a file name\n"
      "  exit(2)\n"
      "end\n"
      "print_string(\"not reached\")\n",
      "return raise argument_count" },
    { "import",
      "Uses a package: code that you or someone else wrote, in a file of its own. import money runs money.edit, or "
      "money/money.edit when the package is a folder. Afterwards its functions are there: Money.add(1, 2).\n"
      "It's searched in the folder of the file with the import in it; in the folder \"packages\" next to your program; in "
      "the folders in EDIT_PATH; and in ~/.local/share/edit_lang/packages. The first one found is used.\n"
      "However often it's imported, it runs once. load_file runs a file again each time, so that's the one for trying out a change.\n"
      "A name with a / or - goes in quotes: import \"shop/money\". A package can do all that your own program can, so read "
      "it first: melbox check FILE shows what it reaches for. edit_lang --build puts packages in the program it makes.",
      "make_folder(\"packages\")\n"
      "write_file(\"packages/help_money.edit\", \"defmodule Money do def add(a, b) do: a + b end\")\n"
      "import help_money\n"
      "print(Money.add(1, 2))              # 3\n",
      "load_file defmodule source library_open" },
    { "load_file",
      "Runs another file as part of this program. Afterwards you can call its functions and use its "
      "@attributes. Its variables stay its own. It gives the last value of that file.\n"
      "A path without a slash in front starts from the folder of the file that's running, so files that "
      "lie together find each other.\n"
      "edit_lang --build puts the files in the program that it makes, if their path is written out here.",
      "write_file(\"help_tools.edit\", \"def twice(x) do: x * 2\", 22)\n"
      "load_file(\"help_tools.edit\")\n"
      "print(twice(21))                    # 42\n",
      "__file__ __loaded__ library_open" },
    { "raise",
      "Stops with an error of your own. If there's a try around it, also further out, its rescue gets the "
      "text. Otherwise the program ends and shows it, with the function and the line. Raise as soon as "
      "something is wrong, and say in the text what it is.",
      "def root_of(n) do\n"
      "  if n < 0 do: raise(\"no root for #{n}\")\n"
      "  r = 0\n"
      "  while (r + 1) * (r + 1) <= n do: r = r + 1\n"
      "  r\n"
      "end\n"
      "print(root_of(30))                  # 5\n"
      "print(try do: root_of(-1) rescue: 0)  # 0\n",
      "try exit __function__" },
    { "assert",
      "Checks something that has to be true. If it is, nothing happens. If it isn't, the program stops with "
      "an error, and for a comparison the error shows what was on both sides. With a second argument, that "
      "text is the message.\n"
      "It's for testing your own functions: put a few asserts below them, or in a file of their own.",
      "def double(x) do: x * 2\n"
      "assert(double(4) == 8)\n"
      "print_string(try do: assert(double(4) == 9) rescue: \"\")   # ()\n"
      "try do\n"
      "  assert(double(1) > 5, \"it's too small\")\n"
      "rescue problem\n"
      "  print_string(problem)             # (assert failed: it's too small, called from ...)\n"
      "end\n",
      "raise try string_equal list_equal" },
    { "print",
      "Shows a value as a whole number, and goes to a new line. For a text you'd see its address, so use "
      "print_string, or print_value, which shows what a value is. For a number with a point, use "
      "print_float. print gives the number back, so it can "
      "stand in the middle of a |> chain.",
      "print(6 * 7)                        # 42\n"
      "5 |> print |> print                 # 5, 5\n"
      "print_string(\"text\")                # text\n",
      "print_string print_value print_float print_hex" },
    { "print_hex",
      "Shows a number in hex, with 0x in front. Each digit is 4 bits, which makes it easy to see the bytes "
      "of an address, of flags or of machine code. For the same as a text, use hex_to_string.",
      "print_hex(255)                      # 0xff\n"
      "print_hex(-1)                       # 0xffffffffffffffff\n",
      "hex_to_string hex_dump print" },
    { "print_string",
      "Shows a text and goes to a new line. #{...} in the text puts values in. It needs a text: a plain "
      "number would be taken as an address, so write print or \"#{x}\". It gives the length of the text.",
      "name = \"Ada\"\n"
      "print_string(\"hello #{name}\")       # hello Ada\n"
      "print_string(\"#{5 + 5}\")            # 10\n",
      "write_string print print_value #" },
    { "write_string",
      "Shows a text and stays on the line, so that the next output follows it. Good for questions, and for "
      "putting a line together from parts. \"\\n\" in a text is a new line. It gives the length of the text.",
      "for i in range(3) do: write_string(\"#{i} \")\n"
      "write_string(\"go\\n\")                # 0 1 2 go\n",
      "print_string read_line" },
    { "print_value",
      "Shows what a value is: a number, a text in quotes, a binary as <<...>>, and a list or map with "
      "everything in it. Use it to find out what you have in a variable. It gives the value back.\n"
      "Edit remembers which addresses are its own texts, lists and maps. An address from allocate is shown "
      "as a number, and so are the 64 bits of a decimal: make a text of it first, or use print_float.",
      "print_value(\"hi\")                   # \"hi\"\n"
      "print_value([1, \"two\", [3]])        # [1, \"two\", [3]]\n"
      "print_value(%{\"a\" => 1})            # %{\"a\" => 1}\n",
      "print print_string hex_dump" },
    { "read_line",
      "Waits until someone types a line and presses Enter, and gives it as a new text, without the Enter. "
      "It's always a text: string_to_integer makes a number of it. At the end of the input (Ctrl+D, or the "
      "end of a file in a pipe) it gives nil. An empty line is \"\", which isn't nil.",
      "write_string(\"Your name? \")\n"
      "name = read_line()\n"
      "print_string(\"hello #{name or \"you\"}\")  # Your name? hello you\n",
      "string_to_integer write_string argument" },
    { "print_float",
      "Shows a decimal and goes to a new line. print would show the same 64 bits as a whole number, because "
      "nothing in them says that it's a decimal. It shows as many digits as it takes to tell this number from "
      "every other one. For fewer, use float_round, or float_to_string with a number of digits. It gives the "
      "number back.",
      "print_float(2.5)                    # 2.5\n"
      "print_float(1.0 /. 3.0)             # 0.3333333333333333\n"
      "print_float(float_round(1.0 /. 3.0, 2))  # 0.33\n"
      "print_float(1.0e20)                 # 1.0e20\n",
      "+. float_to_string float_round print" },
    { "float_to_string",
      "Gives a decimal as a new text, to put into another text or a file. With a second number you choose how "
      "many digits come behind the point, from 0 to 20, and it's rounded to that. That is what you want for "
      "prices and tables: the zeros at the end stay.",
      "x = 2.5\n"
      "print_string(\"x is #{float_to_string(x)}\")  # x is 2.5\n"
      "print_string(float_to_string(x, 2))  # 2.50\n"
      "print_string(float_to_string(2.0 /. 3.0, 3))  # 0.667\n",
      "string_to_float print_float float_round #" },
    { "string_to_float",
      "Reads the decimal at the start of a text, up to the first character that doesn't fit. A whole number is "
      "fine too: \"5\" gives 5.0. A text without a number in it gives 0.0. The point is always a point, never a "
      "comma.",
      "print_float(string_to_float(\"2.5 kg\"))  # 2.5\n"
      "print_float(string_to_float(\"5\") /. 2.0)  # 2.5\n"
      "print_float(string_to_float(\"none\"))  # 0.0\n",
      "float_to_string string_to_integer read_line" },
    { "integer_to_float",
      "Makes a decimal of a whole number, so that you can use it with +. and the others. It changes all the "
      "bits: 5 is 0x5, and 5.0 is 0x4014000000000000. Whole numbers above 9007199254740992 are rounded, because "
      "a decimal has no room for all their digits.",
      "prices = [2.5, 3.5, 4.5]\n"
      "total = list_reduce(prices, 0.0, func sum, x -> sum +. x end)\n"
      "count = list_length(prices)\n"
      "print_float(total /. integer_to_float(count))  # 3.5\n",
      "float_to_integer +. list_length" },
    { "float_to_integer",
      "Makes a whole number of a decimal. What's behind the point is left out, so 3.99 becomes 3 and -3.99 "
      "becomes -3. For the nearest whole number, round it first. If the number is too big for 64 bits, or if "
      "it's nan or infinity, it stops with an error.",
      "print(float_to_integer(3.99))       # 3\n"
      "print(float_to_integer(float_round(3.99)))  # 4\n"
      "print(float_to_integer(-3.99))      # -3\n",
      "float_round integer_to_float" },
    { "float_round",
      "Rounds a decimal to the nearest one with nothing behind the point. A half goes away from 0. With a "
      "second number you choose how many digits stay behind the point, from 0 to 20.\n"
      "The result is a decimal again: float_to_integer makes a whole number of it. Most numbers with digits "
      "behind the point can't be exact, so 1.005 is a tiny bit less than you wrote, and rounds to 1.0.",
      "print_float(float_round(2.5))       # 3.0\n"
      "print_float(float_round(-2.5))      # -3.0\n"
      "print_float(float_round(3.14159, 2))  # 3.14\n"
      "print_float(float_round(1.005, 2))  # 1.0\n",
      "float_to_integer float_to_string" },
    { "float_sqrt",
      "The square root of a decimal: the number that gives x when you multiply it by itself. For a number below "
      "0 it gives nan.",
      "print_float(float_sqrt(9.0))        # 3.0\n"
      "a = 3.0\n"
      "b = 4.0\n"
      "print_float(float_sqrt(a *. a +. b *. b))  # 5.0\n",
      "+. float_power" },
    { "float_absolute",
      "The decimal without its minus. For a whole number, use absolute. To ask whether two decimals are "
      "nearly the same, compare their difference with something small.",
      "print_float(float_absolute(-2.5))   # 2.5\n"
      "print(float_absolute(0.1 +. 0.2 -. 0.3) <. 0.001)   # 1\n",
      "absolute float_round" },
    { "float_minimum float_maximum",
      "The lower and the higher one of two decimals.",
      "print_float(float_minimum(1.5, 2.5))   # 1.5\n"
      "print_float(float_maximum(1.5, 2.5))   # 2.5\n",
      "minimum maximum" },
    { "hex_dump",
      "Shows a piece of memory, 16 bytes on each line: the position, the bytes in hex, and the same bytes "
      "as letters, with a dot for what isn't one. It works for any address: a text, a binary, memory from "
      "allocate, or a file from map_file.\n"
      "With a third argument the positions start at that number. That's for bytes from another machine, to "
      "show the addresses they have there.",
      "hex_dump(\"Hello\", 5)                # (00000000: 4865 6c6c 6f ... Hello)\n"
      "hex_dump(\"Hello\", 5, 0x8000)        # (00008000: 4865 6c6c 6f ... Hello)\n",
      "print_hex load_byte map_file inspect_hex disassemble" },
    { "string_length",
      "The length of a text in bytes. A to Z, digits and signs are one byte each. Letters like é take two, "
      "and an emoji four. For a binary, the 0 bytes in it count too.",
      "print(string_length(\"hello\"))       # 5\n"
      "print(string_length(\"é\"))           # 2\n"
      "print(string_length(\"\"))            # 0\n",
      "string_byte string_slice list_length" },
    { "string_equal",
      "Asks whether two texts read the same, letter by letter: 1 if so, and otherwise 0. Use this and not "
      "==, which only asks whether they're at the same address. Capital and small letters are different.",
      "a = \"hel\" <> \"lo\"\n"
      "print(string_equal(a, \"hello\"))     # 1\n"
      "print(string_equal(\"Yes\", \"yes\"))   # 0\n"
      "print(string_equal(string_lower(\"Yes\"), \"yes\"))  # 1\n",
      "== case string_lower" },
    { "string_contains",
      "Asks whether one text is somewhere inside another: 1 if so, and otherwise 0. string_find tells you "
      "where.",
      "print(string_contains(\"breakfast\", \"fast\"))  # 1\n"
      "print(string_contains(\"breakfast\", \"Fast\"))  # 0\n",
      "string_find string_split" },
    { "string_find",
      "Tells where one text starts inside another, counted in bytes from 0. If it's there more than once, "
      "you get the first place. If it isn't there, you get -1. Don't use the answer as a condition by "
      "itself, because 0 means \"at the start\": compare it with -1.",
      "line = \"color=green\"\n"
      "at = string_find(line, \"=\")\n"
      "print(at)                           # 5\n"
      "print_string(string_slice(line, 0, at))  # color\n"
      "print(string_find(line, \"?\"))       # -1\n",
      "string_contains string_slice string_split" },
    { "string_replace",
      "Gives a new text in which every place that reads like old has new instead. The first text stays as "
      "it was. With \"\" for new, the old parts are taken out.",
      "print_string(string_replace(\"a-b-c\", \"-\", \", \"))  # a, b, c\n"
      "print_string(string_replace(\"1,000,000\", \",\", \"\"))  # 1000000\n",
      "string_split string_find rename" },
    { "string_split",
      "Cuts a text at every separator and gives a list of the parts, without the separators. With \"\" as "
      "the separator you get a list of the letters. The list and its texts are new memory: free_all gives "
      "back all of it.",
      "parts = string_split(\"Ada,Mel,Grace\", \",\")\n"
      "print(list_length(parts))           # 3\n"
      "print_string(list_get(parts, 1))    # Mel\n"
      "free_all(parts)\n",
      "list_join list_get free_all" },
    { "string_upper",
      "Gives a new text with capital letters. Only a to z change: é stays é. The first text stays as it "
      "was.",
      "print_string(string_upper(\"Hello 5\"))  # HELLO 5\n",
      "string_lower string_equal" },
    { "string_lower",
      "Gives a new text with small letters. Only A to Z change. Use it on both sides before string_equal "
      "when capitals shouldn't matter.",
      "print_string(string_lower(\"Hello 5\"))  # hello 5\n",
      "string_upper string_equal" },
    { "string_byte",
      "Gives one byte of a text as a number from 0 to 255. Byte 0 is the first. Outside the text it gives "
      "-1, so a loop can simply go on until then. \"A\" is 65, \"a\" is 97, \"0\" is 48 and a space is 32.",
      "print(string_byte(\"ABC\", 0))        # 65\n"
      "print(string_byte(\"ABC\", 9))        # -1\n"
      "print(string_byte(\"7\", 0) - 48)     # 7\n",
      "string_length string_slice load_byte" },
    { "string_slice",
      "Gives a part of a text as a new text: from byte start (0 is the first), length bytes long. If the "
      "text ends earlier, you get what's there.",
      "print_string(string_slice(\"butterfly\", 0, 6))  # butter\n"
      "print_string(string_slice(\"butterfly\", 6, 100))  # fly\n",
      "string_find string_byte string_split" },
    { "string_trim",
      "Gives a new text without the spaces, tabs and line ends at its start and its end. The ones in the "
      "middle stay. It's useful for what someone typed, or for the lines of a file.",
      "print_string(\"[\" <> string_trim(\"  hi there \\n\") <> \"]\")   # [hi there]\n",
      "read_line string_split" },
    { "string_pad string_pad_left",
      "They make a text as wide as you say, for columns that line up. string_pad puts the spaces behind it "
      "and string_pad_left in front, which is right for numbers. A text that's already wide enough stays as "
      "it is. A third argument is what to fill with, instead of spaces.\n"
      "The width counts letters, so é is one, also where it takes 2 bytes.",
      "print_string(string_pad(\"Ada\", 6) <> \"|\")          # Ada   |\n"
      "print_string(\"|\" <> string_pad_left(\"42\", 5))      # |   42\n"
      "print_string(string_pad_left(\"7\", 3, \"0\"))         # 007\n",
      "string_repeat integer_to_string" },
    { "string_repeat",
      "Gives a new text: the text so many times, one behind the other. 0 times is an empty text.",
      "print_string(string_repeat(\"-\", 10))    # ----------\n"
      "print_string(string_repeat(\"ab\", 3))    # ababab\n",
      "string_pad <>" },
    { "string_starts string_ends",
      "They ask whether a text starts or ends with another one: 1 for yes, or else 0. Capital letters and "
      "small ones are different.",
      "print(string_starts(\"photo.jpg\", \"photo\"))   # 1\n"
      "print(string_ends(\"photo.jpg\", \".jpg\"))      # 1\n"
      "print(string_ends(\"photo.JPG\", \".jpg\"))      # 0\n",
      "string_contains string_find string_lower" },
    { "string_concat",
      "Joins two texts into a new one. It's the same as a <> b, as a function, which fits into a |> chain "
      "or a list_reduce.",
      "print_string(\"snow\" |> string_concat(\"ball\"))  # snowball\n",
      "<> list_join #" },
    { "integer_to_string",
      "Makes a text from a number: 42 becomes \"42\". You need it to join a number to a text with <>. \"#{x}\" "
      "does the same inside a text.",
      "print_string(\"room \" <> integer_to_string(12))  # room 12\n"
      "print(string_length(integer_to_string(1000)))  # 4\n",
      "# string_to_integer hex_to_string" },
    { "hex_to_string",
      "Makes a text from a number, in hex and with 0x in front.",
      "print_string(\"the flags are \" <> hex_to_string(255))  # the flags are 0xff\n",
      "print_hex integer_to_string" },
    { "string_to_integer",
      "Reads the number at the start of a text. What comes from read_line, argument or a file is always a "
      "text, so you need this before you calculate. \"0x\" in front means hex, and a 0 in front octal. It "
      "stops at the first letter that doesn't fit, and without any number it gives 0. So \"0\" and \"abc\" "
      "both give 0.",
      "print(string_to_integer(\"42\") + 1)  # 43\n"
      "print(string_to_integer(\"0xff\"))    # 255\n"
      "print(string_to_integer(\"12 eggs\"))  # 12\n"
      "print(string_to_integer(\"eggs\"))    # 0\n",
      "integer_to_string read_line argument" },
    { "absolute",
      "The number without its minus: absolute(-5) is 5, and absolute(5) is 5. The difference between two "
      "numbers is absolute(a - b), whichever is the higher one. For a decimal, use float_absolute.",
      "print(absolute(-5))                 # 5\n"
      "print(absolute(3 - 10))             # 7\n",
      "minimum maximum float_absolute" },
    { "minimum maximum",
      "The lower and the higher one of two numbers. Together they keep a number between two others: "
      "maximum(0, minimum(x, 100)). For decimals, use float_minimum and float_maximum.",
      "print(minimum(3, 8))                # 3\n"
      "print(maximum(3, 8))                # 8\n"
      "print(maximum(0, minimum(250, 100)))   # 100\n",
      "absolute float_minimum" },
    { "range",
      "Makes a list of numbers. range(5) is 0, 1, 2, 3, 4: it starts at 0 and stops before 5, as in "
      "Python. range(1, 5) starts at 1 and also stops before 5. The third number is the step, which can be "
      "below 0 to count down.\n"
      "In a for, range only counts and makes no list, so it takes no memory, however far it goes. Anywhere "
      "else it's a new list, and free gives it back.",
      "print_value(range(5))               # [0, 1, 2, 3, 4]\n"
      "print_value(range(1, 5))            # [1, 2, 3, 4]\n"
      "print_value(range(10, 0, -5))       # [10, 5]\n"
      "for i in range(2) do: print(i)      # 0, 1\n",
      "for list_map" },
    { "list_length",
      "How many items a list has. The last item is number list_length(x) - 1.",
      "x = [5, 6, 7]\n"
      "print(list_length(x))               # 3\n"
      "print(list_get(x, list_length(x) - 1))  # 7\n"
      "print(list_length([]))              # 0\n",
      "list_get map_length string_length" },
    { "list_get",
      "Gives one item of a list. Item 0 is the first. Without an item n it stops with an error. To see all "
      "of them one by one, use for.",
      "x = [\"a\", \"b\", \"c\"]\n"
      "print_string(list_get(x, 0))        # a\n"
      "print(try do: list_get(x, 3) rescue: -1)  # -1\n",
      "for list_length list_set" },
    { "list_set",
      "Puts x in the place of item n. The list itself changes, and the old item isn't freed. There has to "
      "be an item n already: list_add makes a new one. It gives the list.",
      "x = [1, 2, 3]\n"
      "list_set(x, 1, 20)\n"
      "print_value(x)                      # [1, 20, 3]\n",
      "list_add list_get" },
    { "list_add",
      "Puts x at the end of a list. The list itself changes, and grows as needed. It gives the list, so "
      "you can go on with |>.",
      "x = []\n"
      "list_add(x, 5)\n"
      "x |> list_add(6) |> list_add(7)\n"
      "print_value(x)                      # [5, 6, 7]\n",
      "list_remove list_set [" },
    { "list_remove",
      "Takes item n out of a list and gives it to you. The items after it move up by one. list_remove(x, "
      "0) takes the first, and list_remove(x, list_length(x) - 1) the last.",
      "x = [\"a\", \"b\", \"c\"]\n"
      "print_string(list_remove(x, 0))     # a\n"
      "print_value(x)                      # [\"b\", \"c\"]\n",
      "list_add list_filter" },
    { "list_insert",
      "Puts an item into the list at position n. The item that was there, and all behind it, move up by "
      "one. n can be the length of the list, and then it's the same as list_add. It changes the list "
      "itself, and gives it.",
      "x = [\"a\", \"c\"]\n"
      "list_insert(x, 1, \"b\")\n"
      "print_value(x)                      # [\"a\", \"b\", \"c\"]\n"
      "list_insert(x, 0, \"first\")\n"
      "print_value(list_get(x, 0))         # \"first\"\n",
      "list_add list_remove list_set" },
    { "list_slice",
      "Gives a new list with a part of this one: \"length\" items from position \"start\" on. What reaches past "
      "the end is left out, as in string_slice. The items themselves are the same words, so free the new "
      "list with free and not free_all, if the old one still needs its texts.",
      "x = [5, 6, 7, 8]\n"
      "print_value(list_slice(x, 1, 2))    # [6, 7]\n"
      "print_value(list_slice(x, 2, 100))  # [7, 8]\n",
      "[|] list_concat list_get" },
    { "list_concat",
      "Gives a new list: the items of the first list, and then the items of the second. The two lists stay "
      "as they are.",
      "print_value(list_concat([1, 2], [3]))   # [1, 2, 3]\n",
      "list_add list_slice" },
    { "list_reverse",
      "Turns the list around: the last item becomes the first. It changes the list itself, and gives it.",
      "x = [1, 2, 3]\n"
      "list_reverse(x)\n"
      "print_value(x)                      # [3, 2, 1]\n",
      "list_sort range" },
    { "list_equal",
      "1 if both lists have the same items in the same order, or else 0. Texts are compared as texts, and "
      "lists and maps inside them are compared the same way. == only asks whether it's one and the same "
      "list.",
      "print([1, \"a\"] == [1, \"a\"])         # 0\n"
      "print(list_equal([1, \"a\"], [1, \"a\"]))       # 1\n"
      "print(list_equal([1, [2, 3]], [1, [2, 4]]))   # 0\n",
      "map_equal string_equal ==" },
    { "list_find",
      "Tells at which place x is in a list, counted from 0, or gives -1 if it isn't there. Texts are "
      "compared by their letters. To ask only whether it's there, write list_find(x, y) >= 0.",
      "x = [\"red\", \"green\"]\n"
      "print(list_find(x, \"green\"))        # 1\n"
      "print(list_find(x, \"blue\"))         # -1\n",
      "list_get list_filter map_has" },
    { "list_sort",
      "Sorts a list. The list itself changes, and it's also what you get back. Numbers go from low to "
      "high, and after them the texts, by their bytes, so capital letters come before small ones.\n"
      "With a function you choose the order. It gets two items, and gives true if the first one belongs in "
      "front. For decimals: list_sort(x, func a, b -> a <. b end).",
      "x = [3, 1, 2]\n"
      "list_sort(x)\n"
      "print_value(x)                      # [1, 2, 3]\n"
      "list_sort(x, func a, b -> a > b end)\n"
      "print_value(x)                      # [3, 2, 1]\n",
      "func list_map" },
    { "list_map",
      "Calls a function with each item of a list and gives a new list of the answers. The first list stays "
      "as it was. The function is a func, or the name of one of yours with a : in front.",
      "def double(n) do: n * 2\n"
      "print_value(list_map([1, 2, 3], :double))  # [2, 4, 6]\n"
      "print_value(list_map([1, 2, 3], func n -> n + 100 end))  # [101, 102, 103]\n",
      "list_filter list_reduce for func" },
    { "list_filter",
      "Gives a new list with only some of the items: those for which the function gives true. The first "
      "list stays as it was.",
      "print_value(list_filter([5, 12, 8, 20], func n -> n >= 10 end))  # [12, 20]\n",
      "list_map list_find list_reduce" },
    { "list_reduce",
      "Makes one value from a whole list. The function gets the value so far and the next item, and gives "
      "the new value. The first time, the value so far is start. That's how you add up, find the highest, "
      "or count. For an empty list you get start.\n"
      "With [4, 9, 2], start 0 and a function that adds: 0 + 4 is 4, then 4 + 9 is 13, then 13 + 2 is 15. "
      "The list is at its end, so 15 is the answer.\n"
      "It's a short way to write a loop. In the example, total does the same with for. Use the one you find "
      "easier to read.",
      "x = [4, 9, 2]\n"
      "print(list_reduce(x, 0, func sum, n -> sum + n end))  # 15\n"
      "\n"
      "# the same as a loop\n"
      "def total(numbers) do\n"
      "  sum = 0\n"
      "  for each in numbers do\n"
      "    sum += each\n"
      "  end\n"
      "  return sum\n"
      "end\n"
      "print(total(x))                     # 15\n"
      "\n"
      "# the highest one\n"
      "high = func a, b -> if a > b do: a else: b end\n"
      "print(list_reduce(x, 0, high))      # 9\n",
      "list_map list_filter for" },
    { "list_join",
      "Makes one text from a list, with the separator between the items. Numbers become decimal. It's "
      "string_split the other way around.",
      "print_string(list_join([\"a\", \"b\", 5], \", \"))  # a, b, 5\n"
      "print_string(list_join([\"to\", \"day\"], \"\"))  # today\n",
      "string_split print_value" },
    { "map_length",
      "How many keys a map has.",
      "print(map_length(%{\"Ada\" => 36, \"Mel\" => 40}))  # 2\n",
      "map_keys list_length" },
    { "map_get",
      "Gives the value that belongs to a key, or nil (0) if the map doesn't have that key. If a value can "
      "be 0 itself, ask map_has to tell the two apart. A text key is compared by its letters.",
      "ages = %{\"Ada\" => 36, \"baby\" => 0}\n"
      "print(map_get(ages, \"Ada\"))         # 36\n"
      "print(map_get(ages, \"Mel\"))         # 0\n"
      "print(map_has(ages, \"baby\"))        # 1\n",
      "map_has map_set %" },
    { "map_set",
      "Gives a key a value. A new key is added at the end, and for one that's there already the value "
      "changes. The map itself changes, and it's also what you get back. The map keeps its own copy of a "
      "text key, but not of a text value.",
      "count = %{}\n"
      "for word in [\"tea\", \"milk\", \"tea\"] do\n"
      "  map_set(count, word, map_get(count, word) + 1)\n"
      "end\n"
      "print_value(count)                  # %{\"tea\" => 2, \"milk\" => 1}\n",
      "map_get map_remove" },
    { "map_has",
      "Asks whether a map has a key: 1 if so, and otherwise 0, whatever the key's value is.",
      "ages = %{\"Ada\" => 36}\n"
      "print(map_has(ages, \"Ada\"))         # 1\n"
      "print(map_has(ages, \"Mel\"))         # 0\n",
      "map_get list_find" },
    { "map_remove",
      "Takes a key out of a map and gives you the value it had, or nil (0) if it wasn't there.",
      "ages = %{\"Ada\" => 36, \"Mel\" => 40}\n"
      "print(map_remove(ages, \"Ada\"))      # 36\n"
      "print_value(ages)                   # %{\"Mel\" => 40}\n",
      "map_set map_has" },
    { "map_keys",
      "Gives a new list of the keys, in the order in which they were added. That's how you go through a "
      "map. The texts in it are copies, so free_all on the list leaves the map as it is.",
      "ages = %{\"Ada\" => 36, \"Mel\" => 40}\n"
      "for name in map_keys(ages) do\n"
      "  print_string(\"#{name}: #{map_get(ages, name)}\")  # Ada: 36, Mel: 40\n"
      "end\n",
      "for map_get map_length" },
    { "map_values",
      "Gives a new list of the values in a map, in the order the keys came in. The values are the same "
      "words as in the map, so free the list with free, and not free_all.",
      "ages = %{\"Ada\" => 36, \"Mel\" => 40}\n"
      "print_value(map_values(ages))       # [36, 40]\n",
      "map_keys for list_reduce" },
    { "map_equal",
      "1 if both maps have the same keys, each with the same value, or else 0. The order of the keys "
      "doesn't matter. Texts, lists and maps in them are compared by what's in them.",
      "print(map_equal(%{\"a\" => 1, \"b\" => 2}, %{\"b\" => 2, \"a\" => 1}))   # 1\n"
      "print(map_equal(%{\"a\" => 1}, %{\"a\" => 5}))   # 0\n",
      "list_equal map_get" },
    { "free_all",
      "Gives back a list or a map together with everything in it: the texts, and lists in lists. free(x) "
      "gives back only the list itself. Use free_all when nothing else needs the items, like after "
      "string_split. Don't use what was in it afterwards.",
      "words = string_split(\"one two three\", \" \")\n"
      "print(list_length(words))           # 3\n"
      "free_all(words)\n",
      "free string_split list_folder" },
    { "allocate",
      "Gives you a new piece of memory, filled with 0, and you get its address. Say how many bytes you "
      "need: a 64-bit number takes 8. Keep the address, because you need it to use the memory and to give "
      "it back with free.\n"
      "Edit doesn't check that you stay inside. Writing past the end can damage something else in the "
      "program.",
      "numbers = allocate(3 * 8)           # (room for 3 numbers)\n"
      "store_word(numbers, 10)\n"
      "store_word(numbers + 8, 20)\n"
      "print(load_word(numbers) + load_word(numbers + 8))  # 30\n"
      "print(load_word(numbers + 16))      # 0\n"
      "free(numbers)\n",
      "free store_word load_word hex_dump" },
    { "free",
      "Gives memory back: from allocate, or a text, binary, list, map or func that you don't need anymore. "
      "After that, don't use the address, and don't free it a second time.\n"
      "Edit never frees anything by itself, so you decide what lives how long. For a short program it "
      "doesn't matter, because Linux takes everything back at its end. In a loop that runs for hours it "
      "does.",
      "for i in range(1000) do\n"
      "  text = \"round #{i}\"\n"
      "  free(text)                        # (without this, 1000 texts would stay)\n"
      "end\n"
      "print_string(\"done\")                # done\n",
      "allocate free_all" },
    { "bytes_at",
      "Copies bytes from any place in memory into a new binary. After that edit knows how long it is, so "
      "print_value, <> and the functions for texts work on it.",
      "memory = allocate(8)\n"
      "store_32(memory, 0x04030201)\n"
      "print_value(bytes_at(memory, 4))    # <<1, 2, 3, 4>>\n"
      "free(memory)\n",
      "<< load_byte hex_dump" },
    { "load_word load_32 load_16 load_byte",
      "They read a number from memory: load_byte 1 byte, load_16 2 bytes, load_32 4 bytes, and load_word 8 "
      "bytes, a whole 64-bit word. With more than one byte, the lowest comes first (little-endian), as the "
      "processor keeps them. For the other order, use byte_swap.\n"
      "The number is never below 0, except from load_word. An address where there's no memory is an error "
      "that a rescue can catch.",
      "x = <<1, 2, 3, 4, 5, 6, 7, 8>>\n"
      "print(load_byte(x + 2))             # 3\n"
      "print_hex(load_16(x))               # 0x201\n"
      "print_hex(load_32(x))               # 0x4030201\n"
      "print_hex(load_word(x))             # 0x807060504030201\n",
      "store_word byte_swap string_byte <<" },
    { "store_word store_32 store_16 store_byte",
      "They write a number into memory: store_byte 1 byte, store_16 2 bytes, store_32 4 bytes, and "
      "store_word all 8 bytes of a word. The lowest byte goes first. If the number is too big for the "
      "place, only its low bytes are written.\n"
      "Write only into memory that's yours, from allocate or map_file. Edit doesn't check how long it is.",
      "memory = allocate(16)\n"
      "store_word(memory, 1000)\n"
      "store_byte(memory + 8, 300)         # (300 is 256 + 44: only the 44 fits)\n"
      "print(load_word(memory))            # 1000\n"
      "print(load_byte(memory + 8))        # 44\n"
      "free(memory)\n",
      "load_word allocate free" },
    { "byte_swap byte_swap_32 byte_swap_16",
      "They turn the order of the bytes around: byte_swap all 8 bytes of a word, byte_swap_32 the low 4, "
      "and byte_swap_16 the low 2. The processor keeps the lowest byte first, but network data and many "
      "file formats have the highest first. So swap after loading, or before storing.",
      "print_hex(byte_swap_16(0x1234))     # 0x3412\n"
      "print_hex(byte_swap_32(0x11223344))  # 0x44332211\n"
      "print_hex(byte_swap(1))             # 0x100000000000000\n",
      "load_16 load_32 <<" },
    { "bits",
      "Takes a few bits out of a number: count bits, from bit start on. Bit 0 is the lowest. Many formats "
      "pack several small numbers into one, and this gets them out.",
      "x = 0b1011_0110\n"
      "print(bits(x, 0, 4))                # 6\n"
      "print(bits(x, 4, 4))                # 11\n"
      "print(bits(0xff8800, 8, 8))         # 136\n",
      "& >>> patch_bit" },
    { "signed_8 signed_16",
      "Bytes and 16-bit numbers from a file or a device are never below 0 when they're read: 255 may be "
      "255, or it may stand for -1. If the other side means a number with a sign, these make it one: "
      "signed_8 takes the low 8 bits and signed_16 the low 16. In a binary pattern, x::16-signed does the "
      "same.",
      "print(signed_8(255))                # -1\n"
      "print(signed_8(5))                  # 5\n"
      "print(signed_16(0xfffe))            # -2\n",
      "signed_32 signed bits load_16 instructions" },
    { "read_file",
      "Reads a whole file into new memory and gives it as a text, or as a binary if there are 0 bytes in "
      "it. If it can't, because there's no such file for example, it stops with an error that a rescue can "
      "catch. Give the memory back with free. For a very big file, map_file is better.",
      "write_file(\"help_note.txt\", \"tea\\nmilk\", 8)\n"
      "text = read_file(\"help_note.txt\")\n"
      "for line in string_split(text, \"\\n\") do: print_string(line)  # tea, milk\n"
      "print(try do: read_file(\"/no/such/file\") rescue: 0)  # 0\n",
      "write_file string_split map_file file_size" },
    { "write_file",
      "Writes a text or a binary to a file. If the file is there already, its old content is gone. It gives "
      "the number of bytes written, or a negative error code, that error_text explains.\n"
      "With three arguments it takes any memory: an address and how many bytes. To add at the end of a "
      "file, use append_file.",
      "print(write_file(\"help_note.txt\", \"hello\\n\"))   # 6\n"
      "code = write_file(\"/no/such/folder/x\", \"hi\")\n"
      "if code < 0 do: print_string(error_text(code))  # No such file or directory\n"
      "delete_file(\"help_note.txt\")\n",
      "read_file append_file open error_text" },
    { "append_file",
      "Adds a text or a binary at the end of a file. What's in the file already stays. If there is no such "
      "file, it makes one. It's what a log needs. It gives the number of bytes written, or a negative error "
      "code.\n"
      "With three arguments it takes an address and how many bytes.",
      "append_file(\"help_log.txt\", \"one\\n\")\n"
      "append_file(\"help_log.txt\", \"two\\n\")\n"
      "write_string(read_file(\"help_log.txt\"))   # one, two\n"
      "delete_file(\"help_log.txt\")\n",
      "write_file open format_time" },
    { "file_exists",
      "1 if there is a file, a folder or a device with this name, or else 0. It doesn't say whether you may "
      "read it: read_file or open will tell.",
      "print(file_exists(\".\"))             # 1\n"
      "print(file_exists(\"no_such_file\"))  # 0\n",
      "file_size read_file list_folder" },
    { "rename_file",
      "Gives a file or folder another name, or moves it to another folder on the same disk. If there is a "
      "file with the new name already, that one is gone. It gives 0, or a negative error code.\n"
      "rename (without _file) is something else: it changes the name of a variable in a function.",
      "write_file(\"help_old.txt\", \"hi\")\n"
      "print(rename_file(\"help_old.txt\", \"help_new.txt\"))   # 0\n"
      "print(file_exists(\"help_old.txt\"))  # 0\n"
      "delete_file(\"help_new.txt\")\n",
      "delete_file make_folder error_text" },
    { "delete_file",
      "Deletes a file, right away and for good: there is no trash can. It deletes a folder too, but only an "
      "empty one. It gives 0, or a negative error code.",
      "write_file(\"help_old.txt\", \"hi\")\n"
      "print(delete_file(\"help_old.txt\"))  # 0\n"
      "print_string(error_text(delete_file(\"help_old.txt\")))   # No such file or directory\n",
      "rename_file make_folder error_text" },
    { "make_folder",
      "Makes a new folder. The folder around it has to be there. It gives 0, or a negative error code; "
      "\"File exists\" is one of them.",
      "print(make_folder(\"help_folder\"))   # 0\n"
      "print_string(error_text(make_folder(\"help_folder\")))   # File exists\n"
      "delete_file(\"help_folder\")\n",
      "list_folder delete_file file_exists" },
    { "file_size",
      "How many bytes a file has, or a negative error code, for example if there's no such file. It's also "
      "a quick way to ask whether a file is there.",
      "write_file(\"help_note.txt\", \"12345\", 5)\n"
      "print(file_size(\"help_note.txt\"))   # 5\n"
      "print(file_size(\"/no/such/file\") >= 0)  # 0\n",
      "read_file error_text" },
    { "open",
      "Opens a file or a device, and gives a small number for it, the file descriptor (fd). read, write, "
      "seek and close want that number. Below 0 it's an error code.\n"
      "The mode is :read, :write (makes the file, or empties it), :append (adds at the end) or "
      ":read_write. For a whole file at once, read_file and write_file are shorter.",
      "fd = open(\"help_log.txt\", :write)\n"
      "if fd < 0 do: raise(error_text(fd))\n"
      "write(fd, \"one\\n\", 4)\n"
      "close(fd)\n"
      "fd = open(\"help_log.txt\", :append)\n"
      "write(fd, \"two\\n\", 4)\n"
      "close(fd)\n"
      "write_string(read_file(\"help_log.txt\"))  # one, two\n",
      "read write seek close error_text" },
    { "read",
      "Reads up to length bytes from an open file into your memory, and gives how many it really got. That "
      "can be fewer than you asked for. 0 means that the file is at its end, and below 0 it's an error "
      "code. The next read goes on where this one stopped.",
      "write_file(\"help_note.txt\", \"abcdef\", 6)\n"
      "fd = open(\"help_note.txt\", :read)\n"
      "memory = allocate(100)\n"
      "print(read(fd, memory, 4))          # 4\n"
      "print(read(fd, memory, 100))        # 2\n"
      "print(read(fd, memory, 100))        # 0\n"
      "close(fd)\n"
      "free(memory)\n",
      "open seek read_file allocate" },
    { "write",
      "Writes length bytes from memory to an open file, and gives how many were written, or a negative "
      "error code. For a text, that's write(fd, text, string_length(text)). fd 1 is the normal output, and "
      "fd 2 is the one for errors.",
      "write(1, \"hello\\n\", 6)              # hello\n",
      "open write_file print_string" },
    { "seek",
      "Moves to another place in an open file: the next read or write is there. The offset is counted in "
      "bytes from :start, :current (where you are now) or :end, and can be below 0. It gives the new "
      "place, counted from the start.",
      "write_file(\"help_note.txt\", \"abcdef\", 6)\n"
      "fd = open(\"help_note.txt\", :read)\n"
      "memory = allocate(8)\n"
      "print(seek(fd, -2, :end))           # 4\n"
      "read(fd, memory, 2)\n"
      "print_string(memory)                # ef\n"
      "close(fd)\n"
      "free(memory)\n",
      "read write open" },
    { "close",
      "Closes a file that open gave you. Afterwards its number isn't yours anymore. A program can only "
      "have a certain number of files open (often 1024), so close each one when you're done. It gives 0, "
      "or a negative error code.",
      "fd = open(\"/dev/null\", :read)\n"
      "print(close(fd))                    # 0\n",
      "open tcp_close" },
    { "ioctl",
      "Asks a device something that isn't reading or writing, like the size of a terminal or the speed of "
      "a serial port. Which requests there are depends on the device: the manual pages (man ioctl) and the "
      "kernel's header files have the numbers. argument is a number or an address, as the request wants "
      "it. It gives what the kernel answers, or a negative error code.",
      "# 0x5413 asks a terminal for its size\n"
      "size = allocate(8)\n"
      "if ioctl(1, 0x5413, size) == 0 do\n"
      "  print(load_16(size))              # (its rows)\n"
      "end\n"
      "free(size)\n",
      "open system_call error_text" },
    { "map_file",
      "Makes a file look like memory: you get an address, and the bytes of the file are there. Reading "
      "with load_byte, hex_dump and the like needs no copy, even for a file of many gigabytes. Storing "
      "there changes the file itself, if you may write to it.\n"
      "offset is where in the file to start, and length how many bytes. A length of 0 goes up to the end. "
      "If it can't, it stops with an error. Let go of it with unmap.",
      "program = map_file(\"/proc/self/exe\", 0, 64)\n"
      "print_hex(byte_swap_32(load_32(program)))  # 0x7f454c46\n"
      "unmap(program, 64)\n",
      "unmap hex_dump load_32 read_file" },
    { "unmap",
      "Lets go of memory from map_file. Give the same address and the length. The file stays, with "
      "whatever you changed. Afterwards the address can't be used anymore.",
      "file = map_file(\"/proc/self/exe\", 0, 4096)\n"
      "print(unmap(file, 4096))            # 0\n",
      "map_file free" },
    { "error_text",
      "Tells in words what a negative error code from Linux means. open, read, write and the other "
      "functions for files give such codes instead of stopping. The text is new memory.",
      "fd = open(\"/no/such/file\", :read)\n"
      "if fd < 0 do: print_string(error_text(fd))  # No such file or directory\n",
      "open system_call raise" },
    { "system_call",
      "Calls the Linux kernel directly, for everything that has no function of its own. The number says "
      "which call (man 2 syscalls lists them), and it's a different one on x86-64 and on ARM64. After it "
      "come always 5 arguments: put 0 where the call needs none. It gives the kernel's answer, or a "
      "negative error code.",
      "# getpid, the number of this program: 39 on x86-64, 172 on ARM64\n"
      "number = if string_equal(__machine__, \"x86-64\") do: 39 else: 172\n"
      "print(system_call(number, 0, 0, 0, 0, 0) > 0)  # 1\n",
      "__machine__ error_text ioctl library_open" },
    { "time",
      "The time now, as the number of seconds since the start of 1970 (UTC). To measure how long something "
      "takes, time_milliseconds is finer. For a date to read, ask the date program.",
      "print(time() > 1_700_000_000)       # 1\n"
      "date = command_output(\"date -u -d @0 +%Y\")\n"
      "write_string(date)                  # 1970\n",
      "time_milliseconds sleep" },
    { "time_milliseconds",
      "The time now, in milliseconds (thousandths of a second) since the start of 1970. Ask before and "
      "after something, and the difference is how long it took.",
      "start = time_milliseconds()\n"
      "sleep(20)\n"
      "print(time_milliseconds() - start >= 20)  # 1\n",
      "time sleep" },
    { "format_time",
      "Makes a readable text of a moment. The moment is a number of seconds, as time() gives it, and the "
      "text is in the time zone of your computer. A second argument says how the text looks: %Y is the "
      "year, %m the month, %d the day, %H the hour, %M the minute, %S the second, %A the name of the day "
      "and %B the name of the month. The manual of \"date\" has all of them.",
      "# print_string(format_time(time()))\n"
      "print(string_length(format_time(time())))   # 19\n"
      "print_string(format_time(200000000, \"%Y\"))  # 1976\n",
      "time sleep string_pad_left" },
    { "sleep",
      "Waits. The number is in milliseconds: sleep(1000) is one second. The program does nothing in that "
      "time and uses no processor. Ctrl+C stops it.",
      "for i in range(3, 0, -1) do\n"
      "  print(i)                          # 3, 2, 1\n"
      "  sleep(10)\n"
      "end\n",
      "time_milliseconds" },
    { "random",
      "Gives a number by chance, from 0 up to but not with limit. random(6) + 1 is a die. The numbers come "
      "from the Linux kernel, and are good enough for passwords.",
      "die = random(6) + 1\n"
      "print(die >= 1 and die <= 6)        # 1\n"
      "colors = [\"red\", \"green\", \"blue\"]\n"
      "pick = list_get(colors, random(list_length(colors)))\n"
      "print(list_find(colors, pick) >= 0)  # 1\n",
      "list_get time" },
    { "environment",
      "Gives a setting of the shell as a new text: environment(\"HOME\") is your home folder. Without a "
      "setting of that name it's nil, and with \"or\" you can give a value for that case.",
      "home = environment(\"HOME\") or \"/\"\n"
      "print(string_byte(home, 0) == 47)   # 1\n"
      "print(environment(\"NO_SUCH_SETTING\"))  # 0\n",
      "or run_command __pwd__" },
    { "run_command",
      "Runs a command as if you had typed it in a shell, and waits until it's done. What it prints goes to "
      "the screen. It gives the command's exit code: 0 is fine, and 127 means there's no such command.\n"
      "Never put a text from someone else into a command: \"; rm -rf ~\" in it would run too. Give a list "
      "instead, the program and its words: then there's no shell, and every word stays one word. If there's no "
      "such program, a list gives an error code.",
      "print(run_command(\"test -d /\"))     # 0\n"
      "print(run_command([\"test\", \"-d\", \"/; no\"]))  # 1\n"
      "print(run_command(\"exit 3\"))        # 3\n",
      "command_output exit system_call" },
    { "command_output",
      "Runs a command and gives you what it printed, as a new text, instead of showing it. The new line at "
      "the end is still in it. The same warning goes for it: never put a text from someone else into a "
      "command, but give a list: command_output([\"ls\", folder]).",
      "text = command_output(\"echo hello\")\n"
      "print(string_length(text))          # 6\n"
      "print_string(string_replace(text, \"\\n\", \"\"))  # hello\n"
      "free(text)\n",
      "run_command string_replace string_split" },
    { "list_folder",
      "Gives a sorted list of the names in a folder, files and folders alike, without the path in front. "
      "\".\" is the folder you're in. If it can't, it stops with an error. The list and its texts are new "
      "memory, so give them back with free_all.",
      "names = list_folder(\"/proc/self\")\n"
      "print(list_find(names, \"maps\") >= 0)  # 1\n"
      "free_all(names)\n",
      "__pwd__ file_size free_all for" },
    { "processes",   /* the command: help_show_command finds it */
      "Shows the programs that run on this computer. :processes alone shows the 20 that use the most memory, "
      ":processes signal those with \"signal\" in their name or command, and :processes 1234 everything about "
      "one of them. It works without the colon too, and :ps is the same.\n"
      "Programs can use the same information as functions: process_list() gives all of them, "
      "process_list(\"signal\") searches, process_info(1234) is about one, and process_info() about your own "
      "program. Each process is a map with its pid, name, command, user, state, memory and more. :help "
      "process_info lists what's in it.\n"
      "Free the memory: the lists and maps are new memory, so give them back with free_all. For that a list "
      "needs a name, like found below.\n"
      "On Android you'll only see your own programs, because Android hides the rest.\n"
      "In melbox, code you don't trust can't see your processes: melbox run refuses it.",
      "found = process_list(\"signal\")\n"
      "for p in found do: print_string(map_get(p, \"name\"))  # (one line for each)\n"
      "free_all(found)\n"
      "\n"
      "me = process_info()                 # (this program itself)\n"
      "print(map_get(me, \"pid\"))           # (its number)\n"
      "free_all(me)\n",
      "process_list process_info free_all" },
    { "elf",
      "Shows what's in a program, a library or a .o file. ELF is the kind of file that Linux and Android "
      "keep programs in. The file is only read: nothing in it is run.\n"
      ":elf /bin/ls shows what processor it's for, which libraries it uses, and its sections, with what each is for. "
      ":elf ls finds it too, as the shell would.\n"
      ":elf FILE functions lists the functions in it.\n"
      ":elf FILE NAME shows the machine code of one, with the names of the functions it calls and the texts it uses. If "
      "no function has that name, you get all names with it in them. An address like 0x1139 works too.\n"
      "Many programs have no names inside, because the command strip took them out. Then only the names they "
      "share with libraries are left.\n"
      "In your own program, elf_info, elf_symbols and elf_function give the same as maps and lists.",
      "f = elf_function(\"/proc/self/exe\", \"main\")   # (like :elf /proc/self/exe main)\n"
      "print_string(map_get(f, \"name\"))   # main\n"
      "free_all(f)\n",
      "elf_info elf_symbols elf_function disassemble" },
    { "hardware",
      "Shows what this computer is made of: its processor, caches, memory, temperatures and disks, and the "
      "devices on PCI and USB with their names. Nothing is changed, and it needs no root. Serial numbers are "
      "left out, so you can share it.\n"
      "A program gets the same as a map from hardware_info(). :locations shows the places it comes from.\n"
      "A computer doesn't always tell everything. Android hides most of it, and a virtual machine has no "
      "temperatures.",
      "h = hardware_info()\n"
      "print_string(map_get(h, \"processor\"))  # (like Intel(R) Core(TM) i5-4210U CPU @ 1.70GHz)\n"
      "free_all(h)\n",
      "hardware_info locations processes" },
    { "locations",
      "Shows the places where Linux tells about the hardware, in three tables: those you can read now, those "
      "that need root or a group, and those that this computer doesn't have. It tries them at that moment, so "
      "the tables are different for root and on a Raspberry Pi.\n"
      "Each place has a variable with its path: __pci__ is \"/sys/bus/pci/devices\". :help __pci__ explains how "
      "to use them.\n"
      "For a group, like dialout for serial ports: sudo usermod -aG dialout yourname, then log in again.",
      "print_string(__pci__)               # /sys/bus/pci/devices\n",
      "hardware hardware_info read_file list_folder" },
    { "hardware_info",
      "Gives a map of what this computer is made of. What the computer doesn't tell is 0, \"\" or an empty "
      "list.\n"
      "\"computer\" is its maker and model, and \"processor\" the name of the processor. \"cores\", \"threads\", "
      "\"speed\" (now) and \"speed_max\" are numbers; speeds are in MHz. \"memory\" and \"memory_free\" are in "
      "bytes.\n"
      "The others are lists of maps:\n"
      "\"caches\" with \"level\", \"kind\" (\"data\", \"code\" or \"both\"), \"size\" and \"line\" in bytes.\n"
      "\"temperatures\" with \"name\" and \"degrees\" (Celsius).\n"
      "\"disks\" with \"name\", \"model\", \"size\" in bytes, and \"kind\" (\"spinning\" or \"solid state\").\n"
      "\"pci\" and \"usb\" with \"place\", \"vendor\" and \"device\" (numbers) and \"name\"; pci also has \"kind\".\n"
      "All of it is new memory: give it back with free_all.",
      "h = hardware_info()\n"
      "print(map_get(h, \"threads\") > 0)    # 1\n"
      "print(map_get(h, \"memory\") > 0)     # 1\n"
      "for disk in map_get(h, \"disks\") do: print_string(map_get(disk, \"name\"))  # (like sda)\n"
      "free_all(h)\n",
      "hardware locations process_info free_all" },
    { "__computer__ __cpu__ __cpu_info__ __interrupts__ __memory_map__ __thermal__ __sensors__ __disks__ __pci__ "
      "__pci_names__ __usb__ __usb_names__ __device_tree__ __serial__ __serial_usb__ __i2c__ __gpio__ "
      "__input_event__ __hidraw__ __msr__ __acpi__ __dmi__ __physical_map__ __physical_memory__ __ports__",
      "Its value is a path, as a text: one of the places where Linux tells about the hardware. :locations "
      "shows all of them.\n"
      "Some are a file: read_file(__cpu_info__). Others are a folder: list_folder(__pci__) gives the names in "
      "it, and \"#{__pci__}/#{name}/vendor\" is a file further down. And some need a number behind them, "
      "because there can be several: \"#{__serial_usb__}0\" is the first serial port on USB.\n"
      "The variable is there on every computer, but the place may not be: file_exists tells.\n"
      "Reading is mostly harmless. Writing to __physical_memory__, __ports__, __msr__ or a disk can stop the "
      "computer or destroy data. That needs root, and nothing asks you whether you're sure.",
      "print_string(__cpu__)               # /sys/devices/system/cpu\n"
      "print_string(\"#{__serial_usb__}0\")  # /dev/ttyUSB0\n"
      "print(file_exists(__cpu_info__))    # 1\n",
      "locations hardware_info read_file list_folder file_exists" },
    { "process_list",
      "Gives a list of the programs that run on this computer, in the order of their pid (the number that Linux "
      "gives each one). With a text you only get those that have it in their name or command; capital letters "
      "don't matter. Each one is a map; process_info has what's in it. Linux tells all of this in /proc. On "
      "Android you only see your own programs.\n"
      "To look something up at the prompt, :processes is easier: :processes alone shows the 20 that use the most "
      "memory, :processes firefox searches, and :processes 1234 shows one.\n"
      "The list and everything in it is new memory: give it back with free_all.",
      "found = process_list(\"edit_lang\")\n"
      "for p in found do: print_string(\"#{map_get(p, \"pid\")} \" <> map_get(p, \"name\"))  # (like 4711 edit_lang)\n"
      "free_all(found)\n",
      "process_info command_output free_all" },
    { "process_info",
      "Gives a map about one program that runs now. Without an argument it's about your own program. A process "
      "that isn't there is an error.\n"
      "\"pid\" is its number, and \"parent\" the number of the one that started it. \"name\" is short (Linux cuts it "
      "after 15 letters), and \"command\" is all of it, with its arguments; a part of Linux itself has \"\" there. "
      "\"program\" is its file and \"folder\" the one it works in: \"\" if it isn't yours. \"user\" is who it runs for.\n"
      "\"state\" is \"running\", \"sleeping\" (it waits for something to do), \"waiting\" (for a disk), \"stopped\", "
      "\"zombie\" (it has ended, but its parent didn't ask how) or \"idle\".\n"
      "\"memory\" is in bytes, \"cpu_time\" in milliseconds, \"started\" in seconds since the start of 1970, for "
      "format_time, and \"threads\" is a number. The map is new memory: give it back with free_all.",
      "me = process_info()\n"
      "print(map_get(me, \"pid\") > 0)        # 1\n"
      "above = process_info(map_get(me, \"parent\"))\n"
      "print_string(map_get(above, \"name\"))  # (bash, or what else started it)\n"
      "free_all(me)\n"
      "free_all(above)\n",
      "process_list map_get format_time" },
    { "tcp_connect",
      "Connects to another computer, or to a program on this one. host is a name or an address like "
      "\"127.0.0.1\", and port a number: 80 is for web pages. It gives a file descriptor (fd) for tcp_send, "
      "tcp_recv and tcp_close, or -1 if it didn't work. What's sent isn't encrypted.",
      "# fd = tcp_connect(\"example.com\", 80)\n"
      "# tcp_send(fd, \"GET / HTTP/1.0\\r\\nHost: example.com\\r\\n\\r\\n\")\n"
      "# print_string(tcp_recv(fd, 4096))\n"
      "print(tcp_connect(\"127.0.0.1\", 1))  # -1\n",
      "tcp_send tcp_recv tcp_close tcp_listen" },
    { "tcp_listen",
      "Opens a port, so that others can connect to this program. It gives an fd for tcp_accept, or -1, for "
      "example because the port is taken already. The address \"127.0.0.1\" lets in only this computer, and "
      "\"\" everyone who can reach it. Ports below 1024 need special rights.",
      "server = tcp_listen(\"127.0.0.1\", 0)  # (port 0: Linux picks a free one)\n"
      "print(server >= 0)                  # 1\n"
      "tcp_close(server)\n"
      "# client = tcp_accept(server) would wait for someone here\n",
      "tcp_accept tcp_close tcp_connect" },
    { "tcp_accept",
      "Waits until someone connects to a port from tcp_listen, and gives an fd for that one connection, or "
      "-1. Everything stands still until then. A server does it in a loop: accept, talk, close, and again.",
      "def serve(server) do\n"
      "  while true do\n"
      "    client = tcp_accept(server)\n"
      "    tcp_send(client, \"hello\\n\")\n"
      "    tcp_close(client)\n"
      "  end\n"
      "end\n"
      "# serve(tcp_listen(\"127.0.0.1\", 8080))\n",
      "tcp_listen tcp_recv tcp_send" },
    { "tcp_send",
      "Sends a text or a binary over a connection. It gives the number of bytes sent, or -1. If the other "
      "side reads slowly, it can be fewer than the whole.",
      "def say(fd, text) do\n"
      "  if tcp_send(fd, text) < 0 do: raise(\"the connection is gone\")\n"
      "end\n"
      "print(try do: say(-1, \"hi\") rescue: 0)  # 0\n",
      "tcp_recv tcp_connect <<" },
    { "tcp_recv",
      "Waits for data on a connection and gives what came in, as a new text, or as a binary if there are 0 "
      "bytes in it. most is how many bytes you want at once, up to 65536. You may get only a part of what "
      "was sent, so read on until you have it all. \"\" means that the other side has closed the connection, "
      "or that there was an error.",
      "def read_all(fd) do\n"
      "  all = \"\"\n"
      "  while true do\n"
      "    part = tcp_recv(fd, 4096)\n"
      "    if string_length(part) == 0 do: return all\n"
      "    all = all <> part\n"
      "  end\n"
      "end\n",
      "tcp_send tcp_close string_length" },
    { "tcp_close",
      "Closes a connection, or a port from tcp_listen. The other side then gets \"\" from its tcp_recv. It "
      "gives 0, or -1.",
      "server = tcp_listen(\"127.0.0.1\", 0)\n"
      "print(tcp_close(server))            # 0\n",
      "tcp_connect tcp_accept close" },
    { "http_get",
      "Gets a web page or a file, with http:// or https://. With https it's encrypted, and the certificate "
      "has to be right for this name. If the server sends it on to another address, it goes there.\n"
      "It gives a map: \"status\" is a number (200 is fine, 404 is not found), \"headers\" a map with their "
      "names in small letters, and \"body\" the content, as a text or a binary. A page that says 404 is still "
      "an answer; if there is no answer at all, it's an error that try can catch.\n"
      "https needs the OpenSSL library, which nearly every Linux has. In Termux: pkg install openssl.",
      "# page = http_get(\"https://example.com/\")\n"
      "# print(map_get(page, \"status\"))\n"
      "# print_string(map_get(page, \"body\"))\n"
      "try do\n"
      "  http_get(\"http://127.0.0.1:1/\")\n"
      "rescue problem\n"
      "  print(string_starts(problem, \"http_get\"))   # 1\n"
      "end\n",
      "http_request json_to_value tls_connect map_get" },
    { "http_request",
      "Like http_get, with everything in your hands: the method (\"GET\", \"POST\", \"PUT\", \"DELETE\"), a map "
      "with your own headers, and the body to send, as a text or a binary. nil is no headers, or no body. "
      "It gives the same map as http_get, but doesn't follow the server to another address: then \"status\" "
      "is 301 or 302, and \"location\" is in the headers.",
      "# body = value_to_json(%{\"name\" => \"Ada\"})\n"
      "# headers = %{\"Content-Type\" => \"application/json\"}\n"
      "# answer = http_request(\"POST\", \"https://example.com/people\", headers, body)\n"
      "# print(map_get(answer, \"status\"))\n"
      "print(try do: http_request(\"GET\", \"http://127.0.0.1:1/\", nil, nil) rescue: 0)   # 0\n",
      "http_get value_to_json" },
    { "tls_connect",
      "Connects like tcp_connect, but everything is encrypted, and it checks with a certificate that it's "
      "really this host that answers. It gives a number for tcp_send, tcp_recv and tcp_close, as "
      "tcp_connect does. If it doesn't work, that's an error with the reason.\n"
      "Use it to speak any protocol over TLS yourself. For web pages, http_get does all of it.",
      "# fd = tls_connect(\"example.com\", 443)\n"
      "# tcp_send(fd, \"GET / HTTP/1.0\\r\\nHost: example.com\\r\\n\\r\\n\")\n"
      "# print_string(tcp_recv(fd, 4096))\n"
      "# tcp_close(fd)\n"
      "print(try do: tls_connect(\"127.0.0.1\", 1) rescue: 0)   # 0\n",
      "http_get tcp_send tcp_recv tls_accept" },
    { "tls_accept",
      "Waits for a connection to a server of yours, like tcp_accept, and encrypts it. It needs two files in "
      "the format called PEM: the certificate (with those between it and the root, if there are any) and "
      "its private key. It gives a number for tcp_recv, tcp_send and tcp_close.\n"
      "A visitor who breaks off, or doesn't speak TLS, is an error for you to catch: put it in a try inside "
      "the loop, so that the server goes on.",
      "# server = tcp_listen(\"\", 443)\n"
      "# while true do\n"
      "#   try do\n"
      "#     fd = tls_accept(server, \"certificate.pem\", \"key.pem\")\n"
      "#     tcp_recv(fd, 4096)\n"
      "#     tcp_send(fd, \"HTTP/1.0 200 OK\\r\\n\\r\\nhello\")\n"
      "#     tcp_close(fd)\n"
      "#   rescue problem\n"
      "#     print_string(problem)\n"
      "#   end\n"
      "# end\n"
      "print(try do: tls_accept(-1, \"no.pem\", \"no.pem\") rescue: -1)   # -1\n",
      "tcp_listen tcp_accept tls_connect try" },
    { "json_to_value",
      "Reads a JSON text. An object becomes a map, an array a list, a string a text, and a number a word. A "
      "number with a point or an e becomes a decimal. true is 1, and false and null are 0.\n"
      "A whole number that doesn't fit in 64 bits (above 9223372036854775807) becomes a text, so that no digit "
      "is lost. Some websites number their messages and users like that.\n"
      "A mistake in the text is an error that says what's wrong and on which line. Everything it makes is "
      "new: free_all gives it back.",
      "person = json_to_value(\"{\\\"name\\\": \\\"Ada\\\", \\\"born\\\": [1815, 12, 10]}\")\n"
      "print_string(map_get(person, \"name\"))   # Ada\n"
      "[year | _] = map_get(person, \"born\")\n"
      "print(year)                         # 1815\n"
      "free_all(person)\n",
      "value_to_json map_get http_get" },
    { "value_to_json",
      "Writes a list, a map, a text or a number as JSON, in one line. The keys of a map have to be texts. "
      "Decimals are written with their point, and edit tells them from whole numbers by their size, as "
      "the prompt does.\n"
      "1 is written as 1. Where the other side wants true, false or null, use json_true(), json_false() and "
      "json_null().",
      "print_string(value_to_json([1, \"two\", 2.5]))   # [1,\"two\",2.5]\n"
      "print_string(value_to_json(%{\"ok\" => json_true()}))   # {\"ok\":true}\n",
      "json_to_value json_true http_request" },
    { "json_true json_false json_null",
      "A word in edit can't say that it means true and not 1. These three give a value that value_to_json "
      "writes as true, false or null. They are for writing JSON only: in an if, all three count as true, "
      "because they are the addresses of texts.",
      "print_string(value_to_json([json_true(), json_false(), json_null()]))   # [true,false,null]\n",
      "value_to_json json_to_value" },
    { "source",
      "Gives the source of a function as a new text, as it is now: after an alter it's the new code, with "
      "the baked values in it. The layout is edit's own and comments aren't in it. It's only for your "
      "functions, because edit's own are written in C.",
      "def price(x) do: x + 1\n"
      "write_string(source(:price))        # def price(x) do, (x + 1), end\n",
      "rewrite inspect_ast alter" },
    { "rewrite",
      "Compiles a text with one or more defs in it, and replaces those functions, or makes new ones. "
      "That's how a program can write code for itself: put the text together, and rewrite it. It gives the "
      "version, or 0 if the text has a mistake, and then everything stays as it was.\n"
      "alter does the same with code that stands in the program. Never rewrite a text from someone you "
      "don't trust.",
      "def f(x) do: x + 1\n"
      "print(f(10))                        # 11\n"
      "rewrite(string_replace(source(:f), \"+\", \"*\"))\n"
      "print(f(10))                        # 10\n"
      "revert(:f)\n"
      "print(f(10))                        # 11\n",
      "alter source revert bake" },
    { "revert",
      "Goes back to the version a function had before the last alter, rewrite or patch. Do it again to go "
      "back further. It gives the number of the version that runs now, or 0 if there's none before.",
      "def f(x) do: x + 1\n"
      "alter f(x) do x + 2 end\n"
      "print(f(0))                         # 2\n"
      "revert(:f)\n"
      "print(f(0))                         # 1\n",
      "versions alter patch_hex" },
    { "trace",
      "Shows each call of a function from now on: the values that go in, and with => what comes out. A call "
      "inside a call is indented, so you can watch a function that calls itself. The program runs as usual, "
      "only slower while there's something to show. untrace(:f) stops it.\n"
      "It works for functions made with def. One that's changed by alter while it's traced stays traced, and if a call "
      "changed its own function, the line says which version it has now.\n"
      ":trace f does the same at the prompt.",
      "def fact(0) do: 1\n"
      "def fact(n) do: n * fact(n - 1)\n"
      "trace(:fact)\n"
      "fact(2)                             # (6 lines: fact(2), fact(1), fact(0), and => 1, => 1, => 2)\n"
      "untrace(:fact)\n"
      "print(fact(5))                      # 120\n",
      "untrace versions inspect_asm" },
    { "untrace",
      "Stops showing the calls of a function that trace started. It gives 1, or 0 if it wasn't traced. "
      ":untrace f does the same at the prompt.",
      "def twice(x) do: x * 2\n"
      "trace(:twice)\n"
      "twice(4)                            # (shows twice(4) and => 8)\n"
      "untrace(:twice)\n"
      "print(twice(4))                     # 8\n",
      "trace" },
    { "versions",
      "How many versions a function has: 1 for a new one, and one more with each alter, rewrite or patch. "
      ":history f shows them all at the prompt.",
      "def f(x) do: x\n"
      "print(versions(:f))                 # 1\n"
      "alter f(x) do x + 1 end\n"
      "print(versions(:f))                 # 2\n",
      "revert alter" },
    { "rename",
      "Gives a variable or parameter inside a function another name, and compiles the function again. What "
      "the function does stays the same. The names are written with a : in front. It gives the number of "
      "the new version.",
      "def area(a, b) do: a * b\n"
      "rename(:area, :a, :width)\n"
      "write_string(source(:area))         # def area(width, b) do, (width * b), end\n",
      "source rewrite string_replace" },
    { "snapshot",
      "Writes the program as it is now to a file: its functions with all the changes made to them, and its "
      "@attributes. So a program that rewrote itself can be kept. It gives 1, or 0 if it can't write the "
      "file.",
      "def f(x) do: x\n"
      "alter f(x) do x + 5 end\n"
      "print(snapshot(\"help_snapshot.edit\"))  # 1\n"
      "text = read_file(\"help_snapshot.edit\")\n"
      "print(string_contains(text, \"x + 5\"))  # 1\n",
      "source load_file alter" },
    { "~r",
      "A pattern describes what a text can look like, for string_match, string_matches, "
      "string_replace_match and string_split_match. ~r/.../ is an ordinary text in which a backslash is "
      "only a backslash, so you don't have to write \"\\d\". With a / in it, use ~r\"...\" or ~r|...|.\n"
      "  .        any letter but a line end      \\d \\w \\s   a digit; a letter, digit or _; a blank\n"
      "  [a-z_]   one of these                   [^a-z]     none of these; \\D \\W \\S too\n"
      "  x*       any number of x, also none     x+ x?      at least one; one or none\n"
      "  x{2,5}   2 to 5 of them                 x*? x+?    as few as possible\n"
      "  ( )      a group, which you get too     (?: )      a group only for * and |\n"
      "  a|b      a or b                         ^ $ \\b     start, end, edge of a word\n"
      "In front of it all, (?i) makes capitals the same as small letters, (?m) lets ^ and $ fit at every "
      "line, and (?s) lets . fit a line end.",
      "print_string(~r/\\d+/)               # \\d+\n"
      "print_value(string_match(\"room 12\", ~r/\\d+/))  # [\"12\"]\n"
      "print_value(string_match(\"Hello\", ~r/(?i)HELLO/))  # [\"Hello\"]\n",
      "string_match string_matches string_replace_match string_split_match" },
    { "string_match",
      "Looks for the first place that fits a pattern (:help ~r). It gives a list: item 0 is everything that "
      "fits, item 1 what the first ( ) got, and so on. A group that wasn't used is nil. If nothing fits, "
      "the answer is nil, so it also works in an if. For the whole text, put ^ and $ around the pattern.\n"
      "It takes about as long as the text is, whatever the pattern: no pattern can make it hang.",
      "m = string_match(\"born 1815\", ~r/(\\w+) (\\d+)/)\n"
      "print_value(m)                      # [\"born 1815\", \"born\", \"1815\"]\n"
      "if string_match(\"abc\", ~r/^\\d+$/) do: print(1) else: print(0)  # 0\n"
      "free_all(m)\n",
      "string_matches string_find ~r" },
    { "string_matches",
      "Every place that fits the pattern, one behind the other: a list with what string_match gives for "
      "each. [] if there's none.",
      "for m in string_matches(\"a=1, b=22\", ~r/(\\w)=(\\d+)/) do: print_string(list_get(m, 2))  # 1, 22\n",
      "string_match list_map ~r" },
    { "string_replace_match",
      "A new text in which every match has been changed. In the new text, $1 is what the first ( ) got, $0 "
      "the whole match, and $$ a $. Or give a function: it gets the list that string_match gives, and its "
      "answer, a text, goes in.",
      "print_string(string_replace_match(\"2026-12-27\", ~r/(\\d+)-(\\d+)-(\\d+)/, \"$2/$3/$1\"))  # 12/27/2026\n"
      "twice = func m -> \"#{string_to_integer(list_get(m, 0)) * 2}\" end\n"
      "print_string(string_replace_match(\"3 cats, 4 dogs\", ~r/\\d+/, twice))  # 6 cats, 8 dogs\n",
      "string_replace string_match ~r" },
    { "string_split_match",
      "Like string_split, but the separator is a pattern: any number of blanks, or a comma with or without "
      "one.",
      "print_value(string_split_match(\"one  two, three\", ~r/[\\s,]+/))  # [\"one\", \"two\", \"three\"]\n",
      "string_split list_join ~r" },
    { "string_letters",
      "Counts letters, where string_length counts bytes. In UTF-8, é has two bytes and an emoji four.",
      "print(string_length(\"café\"))        # 5\n"
      "print(string_letters(\"café\"))       # 4\n",
      "string_length string_pad" },
    { "letter_to_integer integer_to_letter",
      "Every letter has a number in Unicode, which is also what stands in \\u in JSON. letter_to_integer "
      "gives that of the first letter, or -1 for an empty text. integer_to_letter gives the letter as a new "
      "text.",
      "print(letter_to_integer(\"A\"))       # 65\n"
      "print(letter_to_integer(\"é\"))       # 233\n"
      "print_string(integer_to_letter(8364))  # €\n",
      "string_byte string_letters" },
    { "url_encode url_decode",
      "Some signs mean something in a web address: & and = and ? and the blank. url_encode writes them as % "
      "and two hex digits. Use it for each name and value that you put into an address, but not for the "
      "whole address. url_decode is the way back, and also reads what a form sends.",
      "print_string(\"https://example.org/find?q=\" <> url_encode(\"salt & pepper\"))  # https://example.org/find?q=salt%20%26%20pepper\n"
      "print_string(url_decode(\"a%20b+c\"))  # a b c\n",
      "http_get http_request html_escape" },
    { "html_escape",
      "Makes a text harmless for a web page: < > & and both quotes become &lt; and so on. Use it for every "
      "text from someone else, or a visitor could put a program of their own into your page.",
      "print_string(html_escape(\"<b>Tom & Jerry</b>\"))  # &lt;b&gt;Tom &amp; Jerry&lt;/b&gt;\n",
      "url_encode string_replace" },
    { "kind_of",
      "What edit knows about a value. A word in memory has no type: edit looks whether it has handed out "
      "something at this address. So a decimal is a \"number\", like the address of something in C.\n"
      "The answer is a text, so compare it with string_equal.",
      "print_string(kind_of(5))            # number\n"
      "print_string(kind_of(\"five\"))       # text\n"
      "print_string(kind_of([5]))          # list\n"
      "def size(x) do: if string_equal(kind_of(x), \"list\") do: list_length(x) else: 1\n"
      "print(size([1, 2, 3]))              # 3\n",
      "print_value string_equal" },
    { "integer_power",
      "x times itself, n times. If the answer doesn't fit in 64 bits, the upper bits are lost, as with *. "
      "For a power below 0 or with a point, use float_power.",
      "print(integer_power(2, 10))         # 1024\n"
      "print(integer_power(-3, 3))         # -27\n",
      "float_power * <<" },
    { "count_bits",
      "How many of the 64 bits are 1. For two words x and y, count_bits(x ^ y) says in how many bits they "
      "differ.",
      "print(count_bits(0b1011))           # 3\n"
      "print(count_bits(-1))               # 64\n",
      "bits & ^" },
    { "float_pi",
      "Pi, half the length around a circle with the radius 1.",
      "print_float(float_pi())             # 3.141592653589793\n",
      "float_sine float_cosine" },
    { "float_sine float_cosine float_tangent",
      "Of an angle in radians: a whole turn is 2.0 *. float_pi(). From degrees, it's x *. float_pi() /. "
      "180.0. The pixels of a circle are cosine for x and sine for y.",
      "print_float(float_sine(float_pi() /. 2.0))   # 1.0\n"
      "print_float(float_cosine(0.0))      # 1.0\n"
      "print_float(float_round(float_tangent(float_pi() /. 4.0), 6))  # 1.0\n",
      "float_angle float_pi" },
    { "float_angle",
      "The angle from the middle, (0, 0), to the point (x, y), in radians. Mind the order: y comes first, "
      "as with atan2 in C.",
      "print_float(float_angle(1.0, 1.0) *. 180.0 /. float_pi())  # 45.0\n",
      "float_tangent float_pi" },
    { "float_power",
      "x to the power of y, and both can have a point: 0.5 gives the square root.",
      "print_float(float_power(2.0, 0.5))  # 1.4142135623730951\n"
      "print_float(100.0 *. float_power(1.03, 10.0) |> float_round(2))  # 134.39\n",
      "integer_power float_sqrt float_exponential" },
    { "float_exponential",
      "e to the power of x; e is 2.718281828459045.",
      "print_float(float_exponential(0.0))  # 1.0\n",
      "float_logarithm float_power" },
    { "float_logarithm",
      "To which power something has to be taken to get x. With one argument that's e, with two it's the "
      "base you give: 10.0 for the number of digits, 2.0 for bits. Below 0 there's no answer, so it gives "
      "nan.",
      "print_float(float_logarithm(1.0))   # 0.0\n"
      "print_float(float_logarithm(1000.0, 10.0))  # 3.0\n"
      "print_float(float_logarithm(256.0, 2.0))  # 8.0\n",
      "float_exponential float_power" },
    { "float_floor float_ceiling",
      "The next whole number below or above, still as a decimal. float_to_integer makes a whole number of "
      "it. That one alone only cuts off what's behind the point, which is something else below 0.",
      "print_float(float_floor(-2.5))      # -3.0\n"
      "print_float(float_ceiling(2.1))     # 3.0\n"
      "print(float_to_integer(-2.5))       # -2\n",
      "float_round float_to_integer" },
    { "float_remainder",
      "What's left of x when y has been taken away as often as possible. It has the sign of x, like %.",
      "print_float(float_remainder(7.5, 2.0))  # 1.5\n",
      "% float_floor" },
    { "time_nanoseconds",
      "A clock for measuring, in billionths of a second. Only the difference between two calls means "
      "something. Unlike time_milliseconds it never jumps when the clock of the computer is set.",
      "start = time_nanoseconds()\n"
      "sleep(2)\n"
      "print((time_nanoseconds() - start) / 1000000 >= 2)  # 1\n",
      "time_milliseconds time" },
    { "time_parts time_parts_utc",
      "A moment in its parts: \"year\", \"month\", \"day\", \"hour\", \"minute\", \"second\", \"weekday\" and "
      "\"day_of_year\". Monday is weekday 1, Sunday 7. time_parts uses the time zone of the computer, and "
      "time_parts_utc is the same everywhere.",
      "t = time_parts_utc(0)\n"
      "print(map_get(t, \"year\"))           # 1970\n"
      "print(map_get(t, \"weekday\"))        # 4\n",
      "format_time string_to_time time" },
    { "string_to_time string_to_time_utc",
      "Reads a date, the way back from format_time: %Y %m %d %H %M %S are year, month, day, hour, minute "
      "and second. The whole text has to fit the format, or it's an error, and so is a day that doesn't "
      "exist. With two moments you can calculate: a day has 86400 seconds.",
      "a = string_to_time_utc(\"2026-12-27\", \"%Y-%m-%d\")\n"
      "b = string_to_time_utc(\"2027-01-01\", \"%Y-%m-%d\")\n"
      "print((b - a) / 86400)              # 5\n"
      "print(try do: string_to_time_utc(\"2026-02-30\", \"%Y-%m-%d\") rescue: -1)  # -1\n",
      "format_time time_parts" },
    { "random_bytes",
      "A new binary of bytes from Linux that nobody can guess: for a key, a token or a salt. bytes_to_hex "
      "and bytes_to_base64 make a text of it.",
      "token = bytes_to_hex(random_bytes(16))\n"
      "print(string_length(token))         # 32\n",
      "random bytes_to_hex" },
    { "start_program",
      "Starts another program and goes on at once, while run_command waits. The command is a list, or a "
      "text for the shell. It gives a map: \"pid\" is its number, and \"input\" and \"output\" are open files. "
      "What you write to \"input\" it reads as if it were typed; what it prints you read from \"output\".\n"
      "Many programs only start when their input ends: close it when you've written everything. At the end, "
      "close \"output\" and call wait_program, or the ended program stays in the list of Linux. If neither "
      "side reads, both wait for ever: so read what a program prints before you write a lot more.",
      "p = start_program([\"sort\"])\n"
      "write_text(map_get(p, \"input\"), \"pear\\napple\\n\")\n"
      "close(map_get(p, \"input\"))\n"
      "print_string(read_line(map_get(p, \"output\")))  # apple\n"
      "close(map_get(p, \"output\"))\n"
      "print(wait_program(map_get(p, \"pid\")))  # 0\n",
      "wait_program write_text read_line run_command" },
    { "wait_program",
      "Waits until a program from start_program ends, and gives its exit code. If a signal ended it, that's "
      "128 and the signal: 143 for \"end\". For a program that this one didn't start, it's an error code.",
      "p = start_program([\"sh\", \"-c\", \"exit 3\"])\n"
      "print(wait_program(map_get(p, \"pid\")))  # 3\n",
      "start_program send_signal" },
    { "send_signal",
      "Sends a program a signal: \"end\" asks it to stop, and it can still save something; \"kill\" stops it at "
      "once; \"interrupt\" is Ctrl+C; \"pause\" and \"continue\" hold it and let it go on; \"reload\" makes many "
      "servers read their settings again. \"user_1\", \"user_2\" and a number work too, and 0 only asks whether "
      "the program is there. It gives 0 or an error code.",
      "p = start_program([\"sleep\", \"20\"])\n"
      "print(send_signal(map_get(p, \"pid\"), \"end\"))  # 0\n"
      "print(wait_program(map_get(p, \"pid\")))  # 143\n",
      "start_program wait_program process_list" },
    { "set_environment",
      "Changes a setting for this program and for those that it starts from now on. The shell you started "
      "it from doesn't notice. nil takes the setting away.",
      "set_environment(\"GREETING\", \"hello\")\n"
      "write_string(command_output(\"echo $GREETING\"))  # hello\n"
      "set_environment(\"GREETING\", nil)\n"
      "print(environment(\"GREETING\"))      # 0\n",
      "environment run_command" },
    { "change_folder",
      "Changes the folder in which a path without a slash in front starts, as cd does in the shell. "
      "Programs that you start get it too. It gives 0 or an error code.",
      "print(change_folder(\"/\"))           # 0\n"
      "print_string(__pwd__)               # /\n",
      "__pwd__ list_folder" },
    { "copy_file",
      "Copies a file, with its rights. If the new one exists, it's replaced. It gives the number of bytes, "
      "or an error code.",
      "write_file(\"help_a.txt\", \"hello\")\n"
      "print(copy_file(\"help_a.txt\", \"help_b.txt\"))  # 5\n"
      "print_string(read_file(\"help_b.txt\"))  # hello\n"
      "delete_file(\"help_a.txt\")\n"
      "delete_file(\"help_b.txt\")\n",
      "rename_file read_file delete_file" },
    { "read_text",
      "Reads from anything that's open: a file, a program from start_program, or a connection. It waits "
      "until something is there and gives it as a new text, at most so many bytes. That can be less than "
      "you asked for; \"\" is the end.",
      "p = start_program([\"echo\", \"hello\"])\n"
      "write_string(read_text(map_get(p, \"output\"), 1000))  # hello\n"
      "wait_program(map_get(p, \"pid\"))\n",
      "read_line write_text read tcp_recv" },
    { "write_text",
      "Writes a whole text or binary to anything that's open, and gives the number of bytes. If nobody "
      "reads it any more, because the program at the other end is gone, that's an error code and not the "
      "end of yours.",
      "fd = open(\"help_w.txt\", :write)\n"
      "print(write_text(fd, \"hello\\n\"))    # 6\n"
      "close(fd)\n"
      "delete_file(\"help_w.txt\")\n",
      "read_text read_line write open" },
    { "read_key",
      "Waits for one key, without Enter, and doesn't show it. It gives a text: \"a\", \"é\", \"enter\", \"tab\", "
      "\"backspace\", \"escape\", \"delete\", \"up\", \"down\", \"left\", \"right\", \"home\", \"end\", \"page_up\", "
      "\"page_down\", \"f1\" to \"f12\", and with others \"ctrl+x\", \"alt+x\", \"shift+up\". Ctrl+C still ends the "
      "program.\n"
      "With a number it waits at most so many milliseconds, and gives nil if there was no key. So a game "
      "can go on by itself; 0 only looks. If the program isn't at a terminal, it reads what's in the file "
      "or pipe.",
      "def step(key) do\n"
      "  cond do\n"
      "    key == nil -> \"nothing pressed\"\n"
      "    string_equal(key, \"up\") -> \"jump\"\n"
      "    true -> \"other key\"\n"
      "  end\n"
      "end\n"
      "print_string(step(\"up\"))            # jump\n",
      "read_line read_secret window_size" },
    { "read_secret",
      "Asks a question and gives the line that's typed, but nothing of it shows on the screen. For "
      "passwords.",
      "def ask() do: read_secret(\"Password: \")\n"
      "print(versions(:ask))               # 1\n",
      "read_line read_key" },
    { "window_size",
      "How many letters fit in the window: a new map with \"width\" and \"height\". nil if there's no window, "
      "for example in a pipe. Ask again before you draw, because the window can change.",
      "size = window_size()\n"
      "width = if size do: map_get(size, \"width\") else: 80\n"
      "print(width > 0)                    # 1\n",
      "read_key string_pad" },
    { "host_address",
      "Looks up the IPv4 address of a computer. nil if nobody knows it.",
      "print_string(host_address(\"localhost\"))  # 127.0.0.1\n",
      "tcp_connect udp_send" },
    { "udp_open udp_send udp_receive",
      "UDP sends single packets, without a connection: for games, for finding devices, for DNS. A packet "
      "can get lost, and nobody tells you.\n"
      "udp_open(address, port) gives an fd, or -1. \"\" is every address of this computer, and port 0 is for "
      "a program that only asks. udp_send(fd, host, port, data) sends one packet and gives its bytes, or "
      "-1. udp_receive(fd) waits for one: a map with \"data\", and with the \"address\" and \"port\" to answer "
      "to. close(fd) ends it.",
      "here = udp_open(\"127.0.0.1\", 45123)\n"
      "other = udp_open(\"127.0.0.1\", 0)\n"
      "print(udp_send(other, \"127.0.0.1\", 45123, \"hello\"))  # 5\n"
      "packet = udp_receive(here)\n"
      "print_string(map_get(packet, \"data\"))  # hello\n"
      "close(here)\n"
      "close(other)\n",
      "tcp_connect host_address close" },
    { "library_open",
      "Opens a C library, so that you can call its functions. \"\" is the C library that's always there, "
      "\"libm.so.6\" is one that the system finds by its name, and \"./mine.so\" is your own file. It gives a "
      "value for library_function, or stops with an error. EXTENDING.txt shows how to write one.\n"
      "C code can do anything, and edit can't check it. Wrong arguments can crash the program.",
      "c = library_open(\"\")\n"
      "absolute = library_function(c, \"labs\")\n"
      "print(absolute.(-5))                # 5\n"
      "library_close(c)\n",
      "library_function signed_32 library_close" },
    { "library_function",
      "Gives the address of a function in a library from library_open. Put it in a variable and call it "
      "with a dot. You can give up to 6 numbers or addresses, and get one back. If there's no such function, "
      "it stops with an error.\n"
      "C takes decimals in other registers than whole numbers, and a word doesn't say which one it is. So if "
      "double or float is in it, give the whole line from the C manual instead of the name. Then edit puts "
      "every value where C wants it. Without that line you'd get a strange number. The line helps with int "
      "too: you don't need signed_32 then.",
      "c = library_open(\"\")\n"
      "strlen = library_function(c, \"strlen\")\n"
      "print(strlen.(\"hello\"))             # 5\n"
      "pow = library_function(c, \"double pow(double x, double y)\")\n"
      "print_float(pow.(2.0, 0.5))         # 1.4142135623730951\n"
      "library_close(c)\n",
      "library_open signed_32 address.()" },
    { "library_close",
      "Closes a library. The addresses of its functions can't be called after that, so do it at the end, "
      "or not at all: Linux closes everything when the program ends.",
      "c = library_open(\"\")\n"
      "library_close(c)\n"
      "print_string(\"closed\")              # closed\n",
      "library_open library_function" },
    { "signed_32",
      "Many C functions give an int, which has only 32 bits. If it's below 0, edit would see a big number "
      "instead: -1 looks like 4294967295. signed_32 makes the right number of it. For a C function that "
      "gives a long or an address, you don't need it, and neither when you gave library_function the whole line "
      "from C.",
      "print(signed_32(0xffffffff))        # -1\n"
      "print(signed_32(5))                 # 5\n"
      "c = library_open(\"\")\n"
      "to_number = library_function(c, \"atoi\")\n"
      "print(signed_32(to_number.(\"-12\")))  # -12\n",
      "library_function << load_32" },
    { "inspect_ast",
      "Shows the source of a function as edit keeps it. source(:f) gives the same as a text, for use in a "
      "program. edit's own functions are written in C, so they have none; inspect_asm(:print) shows their "
      "machine code.",
      "def f(x) do: x + 1\n"
      "inspect_ast(:f)                     # (shows def f(x) do ...)\n",
      "source inspect_asm inspect_all" },
    { "inspect_asm",
      "Shows the machine code of a function as instructions: on each line the offset, the bytes, and what "
      "they do. That's what the processor really runs. The offsets are the ones that patch_hex wants. :asm "
      "f is the same at the prompt.\n"
      "Write the name with a colon. inspect_asm(source) doesn't work, because source without a colon is "
      "the name of a variable, and there's no such variable. inspect_asm(:source) works: :source is the "
      "name of the function. The other functions that start with inspect_, code_address, code_length and "
      "read_byte want the colon too.\n"
      "It works for edit's own functions, like this one. They're written in C, so there's no edit code to "
      "show, but the C compiler made machine code of them. What stands behind a ; is the C function "
      "that's called there, or the text that's used. Their code can be read, but not patched. Some have "
      "more than one form, and then you say which: inspect_asm(:range/2) is the range with 2 arguments. "
      "load_word, store_byte, byte_swap and the like have no code of their own: each becomes an "
      "instruction in the function that uses it.",
      "def f(x) do: x + 10\n"
      "inspect_asm(:f)                     # (shows push rbp, mov rbp, rsp, ...)\n"
      "inspect_asm(:absolute)              # (one of edit's own: a few instructions)\n",
      "inspect_hex patch_hex code_address" },
    { "inspect_hex",
      "Shows the machine code of a function as bytes in hex, with the offset in front of each line. The "
      "offsets are the ones for read_byte and patch_hex. :hex f is the same at the prompt.",
      "def f(x) do: x + 10\n"
      "inspect_hex(:f)                     # (one of the bytes is 0a, the 10)\n",
      "inspect_asm patch_hex hex_dump" },
    { "inspect_binary",
      "Shows the machine code of a function as bits. Handy before a patch_bit, to see which bit to change. "
      ":binary f is the same at the prompt.",
      "def f(x) do: x + 10\n"
      "inspect_binary(:f)                  # (its bytes, each as 8 bits)\n",
      "patch_bit inspect_hex" },
    { "inspect_all",
      "Shows everything about a function, one after the other: its source, its instructions, its bytes and "
      "its bits. :all f is the same at the prompt.",
      "def f(x) do: x + 10\n"
      "inspect_all(:f)                     # (source, instructions, bytes and bits)\n",
      "inspect_ast inspect_asm inspect_hex inspect_binary" },
    { "code_address",
      "Tells where in memory the machine code of a function is, or gives 0 if there's no such function. "
      "You can call that address with a dot, or give it to another function. The address stays with this "
      "version: after an alter, ask again to get the new one.",
      "def double(x) do: x * 2\n"
      "f = code_address(:double)\n"
      "print(f.(21))                       # 42\n"
      "alter double(x) do x * 3 end\n"
      "print(f.(21))                       # 42\n"
      "print(code_address(:double).(21))   # 63\n",
      "address.() func code_length" },
    { "code_length",
      "How many bytes of machine code a function has, or -1 if there's no such function. Together with "
      "code_address you can read all of it.",
      "def f(x) do: x\n"
      "size = code_length(:f)\n"
      "print(size > 0)                     # 1\n"
      "code = bytes_at(code_address(:f), size)\n"
      "print(string_length(code) == size)  # 1\n",
      "code_address inspect_hex read_byte" },
    { "read_byte peek",
      "Gives one byte of a function's machine code. The offset is counted from its first byte, as "
      "inspect_hex and inspect_asm show it. peek is another name for it.",
      "def f(x) do: x\n"
      "print(read_byte(:f, 0) == load_byte(code_address(:f)))  # 1\n",
      "patch_hex inspect_hex code_length" },
    { "patch_hex patch_byte poke",
      "Writes bytes straight into a function's machine code, from this offset on. Look up the offset with "
      "inspect_asm first. You can give several bytes at once. The patched code is a new version, so "
      "revert(:f) takes the change back. It gives the number of that version. patch_byte and poke are "
      "other names for it.\n"
      "The bytes are the processor's own, so x86-64 and ARM64 need different ones. Wrong bytes can crash "
      "the program. 04_mel_patch.edit is a whole example.",
      "def add_ten(x) do: x + 10\n"
      "if string_equal(__machine__, \"x86-64\") do\n"
      "  # find the byte 0a, which is the 10, and make it 42\n"
      "  at = 0\n"
      "  while read_byte(:add_ten, at) != 10 do: at = at + 1\n"
      "  patch_hex(:add_ten, at, 42)\n"
      "  print(add_ten(5))                 # (47)\n"
      "  revert(:add_ten)\n"
      "end\n"
      "print(add_ten(5))                   # 15\n",
      "inspect_asm read_byte patch_bit revert" },
    { "patch_bit",
      "Sets a single bit in a function's machine code to 0 or 1. offset says which byte, and bit which of "
      "its bits: 0 is the lowest, 7 the highest. The changed code is a new version, so revert(:f) takes it "
      "back.",
      "def add_ten(x) do: x + 10\n"
      "if string_equal(__machine__, \"x86-64\") do\n"
      "  at = 0\n"
      "  while read_byte(:add_ten, at) != 10 do: at = at + 1\n"
      "  patch_bit(:add_ten, at, 0, 1)\n"
      "  print(add_ten(5))                 # (16: with bit 0 set, the 10 is 11)\n"
      "  revert(:add_ten)\n"
      "end\n"
      "print(add_ten(5))                   # 15\n",
      "patch_hex inspect_binary bits" },
    { "disassemble",
      "Shows the machine code of another computer as instructions: the address, the bytes, and what they "
      "do. The code is a binary, from read_file, <<...>> or bytes_at. Nothing of it is run. It gives the "
      "number of instructions.\n"
      "The processors: \"6502\" (Commodore 64, Apple II, NES), \"z80\" (ZX Spectrum, MSX, CP/M), \"gameboy\" and "
      "\"avr\" (Arduino Uno) have 8 bits, \"8086\" (DOS, boot sectors) has 16, and \"80386\" (PCs), \"arm\" (the "
      "Raspberry Pi 1, 2 and Zero) and \"thumb\" (ARM with short instructions) have 32. \"x86-64\" (PCs of "
      "today) and \"arm64\" (phones, Raspberry Pi 3, 4 and 5) have 64.\n"
      "The third argument is the address of the first byte in its own machine: 0x8000 for the kernel.img or "
      "kernel7.img of a Raspberry Pi, 0x7c00 for a boot sector, 0x100 for a .com file of DOS. The places that jumps go to "
      "are only right when that's right.\n"
      "Bytes that are no instruction are shown as .byte, .half or .word. Data between the code can look "
      "like instructions; edit only knows the constants that ARM code loads from behind itself. Numbers are "
      "written 0x10 for every processor. For the code of your functions and of edit's own, use inspect_asm.",
      "code = <<0xa9, 5, 0x8d, 0x20, 0xd0, 0x60>>\n"
      "disassemble(code, \"6502\", 0xc000)   # (0xc000: a9 05  lda #0x05, and 2 more lines)\n",
      "instructions find_texts hex_dump inspect_asm" },
    { "instructions",
      "The same as disassemble, as a list for your program to work with. Each instruction is a map:\n"
      "\"address\" is where it is in its own machine, \"length\" its bytes, and \"text\" what disassemble shows.\n"
      "\"flow\" says what runs after it: \"next\", \"jump\", \"branch\" (jumps or goes on), \"call\", \"return\" or "
      "\"stop\". It's \"constant\" for data that ARM code loads, and \"unknown\" for bytes that are no "
      "instruction.\n"
      "\"target\" is where a jump, branch or call goes, and \"data\" the address an instruction reads or "
      "writes. They are only there when the code itself says it; ask with map_has.\n"
      "free_all gives everything back.",
      "code = <<0x20, 0x34, 0x12, 0x60>>\n"
      "for i in instructions(code, \"6502\", 0x8000) do\n"
      "  print_string(map_get(i, \"text\"))  # jsr 0x1234, rts\n"
      "end\n",
      "disassemble find_texts map_has for" },
    { "code_blocks",
      "Cuts machine code into blocks, to see where it can go. A block runs from its first instruction to its "
      "last without a choice. The arguments are those of disassemble.\n"
      "Each block is a map: \"address\", \"length\" in bytes, and \"count\", how many instructions it has. \"ends\" says how it "
      "ends: \"jump\", \"branch\" (a decision), \"return\", \"stop\", or \"next\" if it just goes on into the "
      "next block. \"next\" is a list of the addresses where it can go from there, and \"calls\" a list of the "
      "functions it calls. A place that's only known while the code runs isn't in them.\n"
      "Two places in \"next\" are an if, and one that goes back to an earlier address is a loop.\n"
      "free_all gives everything back.",
      "# dex, bne back to dex, rts: counts down to 0\n"
      "code = <<0xca, 0xd0, 0xfd, 0x60>>\n"
      "for b in code_blocks(code, \"6502\", 0x8000) do\n"
      "  print_value(map_get(b, \"next\"))   # [32768, 32771], []\n"
      "end\n",
      "instructions disassemble elf_function" },
    { "hash",
      "A hash is a fingerprint of data: a short text that is completely different as soon as one bit of the"
      " data is. If two hashes are the same, so is the data.\n"
      "The second value is the method. Take \"sha256\" or \"sha512\" for evidence. \"md5\" and \"sha1\" are still "
      "in many lists, but someone who wants to can make two files with the same one. \"crc32\" only finds "
      "accidents, not intent.\n"
      "The result is a new text of hex digits. hash works on the text or binary itself; for a file there is"
      " hash_file.",
      "print_string(hash(\"abc\", \"md5\"))      # 900150983cd24fb0d6963f7d28e17f72\n"
      "print_string(hash(\"abc\", \"crc32\"))    # 352441c2\n"
      "print(string_length(hash(\"\", \"sha256\")))  # 64\n",
      "hash_file bytes_to_hex compare_bytes" },
    { "hash_file",
      "The hash of a file: the same as sha256sum, md5sum and the others give. It reads the file piece by "
      "piece, so the file can be bigger than the memory, and a disk like /dev/sda works too (as root).\n"
      "Write the hash of evidence down before you look at it, and work it out again afterwards: that shows "
      "that nothing changed.",
      "write_file(\"help_a.txt\", \"abc\")\n"
      "print_string(hash_file(\"help_a.txt\", \"sha1\"))  # a9993e364706816aba3e25717850c26c9cd0d89d\n",
      "hash file_info" },
    { "file_info",
      "What Linux knows about a file, as a new map. The file isn't opened, so its times stay as they are.\n"
      "\"kind\" is \"file\", \"folder\", \"link\", \"device\", \"pipe\" or \"socket\", and a link also has its \"target\". "
      "\"size\" is in bytes, \"rights\" as ls -l writes them. Then there are \"owner\", \"group\", \"inode\" and "
      "\"links\".\n"
      "The times are seconds, for format_time: \"modified\" (the content was written), \"accessed\" (it was "
      "read), \"changed\" (its name, rights or content), and \"created\", 0 if the disk doesn't say. Each also "
      "has its nanoseconds: \"modified_nanoseconds\" and so on. Anyone can set \"modified\" and \"accessed\" to "
      "any time, but not \"changed\". So a \"changed\" long after \"modified\", or nanoseconds that are exactly "
      "0, can mean that someone turned a clock back. It can also be an unpacked archive.",
      "write_file(\"help_a.txt\", \"abc\")\n"
      "info = file_info(\"help_a.txt\")\n"
      "print_string(map_get(info, \"kind\"))  # file\n"
      "print(map_get(info, \"size\"))         # 3\n"
      "print(time() - map_get(info, \"modified\") < 5)  # 1\n"
      "free_all(info)\n",
      "file_type format_time_utc time_from list_folder" },
    { "file_type",
      "What a file really is. It looks at the bytes, and never at the name: so a program called holiday.jpg"
      " is \"exe\" or \"elf\".\n"
      "It takes the path, or a binary with the start of the file in it (a text is always taken as a path). "
      "It knows about 70 formats: pictures, sound, documents, packed files, programs, and what's often in "
      "an investigation, like \"sqlite\", \"windows_events\", \"windows_registry\", \"pcap\", \"luks\" and copies of "
      "disks (\"ntfs\", \"ext\", \"fat\", \"disk\"). Something with only letters in it is \"text\", and what it "
      "doesn't know is \"unknown\".",
      "print_string(file_type(\"/proc/self/exe\"))  # elf\n"
      "print_string(file_type(<<\"GIF89a\", 0, 0>>))  # gif\n"
      "write_file(\"holiday.jpg\", \"only text\")\n"
      "print_string(file_type(\"holiday.jpg\"))  # text\n",
      "find_files elf_info find_pattern" },
    { "find_files",
      "Finds files inside other data: a copy of a disk, a memory dump, a firmware. This is called carving. "
      "Deleting a file mostly takes away only its name, and until something else is written there, its "
      "bytes are still on the disk.\n"
      "It takes the path or a binary, and gives a list of maps with \"offset\", \"length\" and \"type\". \"length\""
      " is 0 when the format doesn't say where it ends. A file that was stored in several places on the "
      "disk is only found up to the first gap.\n"
      "To save one: open the disk, seek to the offset, read that many bytes and write_file them.",
      "disk = <<0::64, \"GIF89a\", 1::16-little, 1::16-little, 0, 0, 0, 0x3b, 0::64>>\n"
      "for file in find_files(disk) do\n"
      "  print_string(\"#{map_get(file, \"type\")} at #{map_get(file, \"offset\")}, #{map_get(file, \"length\")} bytes\")  # gif at 8, 14 bytes\n"
      "end\n",
      "file_type find_pattern disk_partitions seek" },
    { "disk_partitions",
      "How a disk, or a copy of one, is divided. It takes the path or a binary, knows both kinds of tables "
      "(MBR and GPT), and gives a list of maps with \"number\", \"start\", \"length\", \"type\" and \"name\". \"start\""
      " and \"length\" are in bytes: ready for seek and map_file.\n"
      "\"type\" is a word like \"linux\", \"efi\" or \"windows data\", or the number itself if edit doesn't know "
      "it. The list is empty if there's no table, for example in a copy of only one partition: ask "
      "file_type then. If a damaged table says something impossible, \"start\" is -1 and \"length\" 0.",
      "def zeros(count) do: bytes_at(allocate(count), count)\n"
      "line = <<0x80, 0, 0, 0, 0x83, 0, 0, 0, 2048::32-little, 4096::32-little>>\n"
      "disk = zeros(446) <> line <> zeros(48) <> <<0x55, 0xaa>>\n"
      "part = list_get(disk_partitions(disk), 0)\n"
      "print_string(map_get(part, \"type\"))  # linux\n"
      "print(map_get(part, \"start\"))        # 1048576\n"
      "print(list_length(disk_partitions(zeros(512))))  # 0\n",
      "find_files file_type map_file seek" },
    { "find_pattern",
      "Finds bytes, in a file of any size or in a binary, and gives a list of all the places. The pattern "
      "is a text of hex bytes; a ? stands for any digit. So \"7f 45 4c 46 ?? 01\" is five fixed bytes with "
      "one between them that can be anything, and \"4?\" is 40 to 4f. The rules that describe malware (YARA) "
      "write them in the same way.\n"
      "The first value is a path or a binary. A text is always taken as a path; string_find looks inside a "
      "text.",
      "code = <<0x55, 0x48, 0x89, 0xe5, 0x90, 0x48, 0x8b, 0xe5>>\n"
      "print_value(find_pattern(code, \"48 ?? e5\"))  # [1, 5]\n"
      "print_value(find_pattern(code, \"5?\"))        # [0]\n",
      "find_texts find_files string_find disassemble" },
    { "find_wide_texts",
      "find_texts looks for one byte for each letter. Windows writes most of its texts with two bytes for "
      "each (UTF-16), so they stay hidden from it. This one finds those: a map from the position to the "
      "text, for 4 letters or more, or your own shortest length.\n"
      "It finds letters without accents.",
      "data = <<1, \"h\", 0, \"i\", 0, \"d\", 0, \"e\", 0, 2>>\n"
      "print_value(find_wide_texts(data))   # %{1 => \"hide\"}\n"
      "print_value(find_texts(data))        # %{}\n",
      "find_texts find_pattern" },
    { "compare_bytes",
      "Where two binaries (or texts) differ. It gives a list with a map for each run of different bytes: "
      "\"offset\" and \"length\". An empty list means they're the same. If one is longer, its extra bytes count"
      " as a difference too.\n"
      "Use it to see what an update, or someone else, changed in a program.",
      "print_value(compare_bytes(\"hello world\", \"hellO wOrld\"))  # [%{\"offset\" => 4, \"length\" => 1}, %{\"offset\" => 7, \"length\" => 1}]\n"
      "print(list_length(compare_bytes(\"same\", \"same\")))  # 0\n",
      "hash find_pattern hex_dump" },
    { "entropy",
      "Measures disorder, in bits for each byte: a decimal from 0.0 (always the same byte) to 8.0 (every "
      "byte equally often). English text has about 4.5 and machine code about 6. Above 7.9, something is "
      "packed or encrypted: a secret container, or malware that hides its code.\n"
      "It needs some data for that: with less than a few hundred bytes the number is always low.",
      "print_float(entropy(\"aaaaaaaa\"))      # 0.0\n"
      "print_float(entropy(\"abcdabcd\"))      # 2.0\n"
      "print(entropy(read_file(\"/proc/self/exe\")) <. 7.5)  # 1\n",
      "find_files file_type hash" },
    { "bytes_to_hex",
      "Writes every byte of a text or binary as two hex digits, in a new text. hex_to_bytes goes the other "
      "way, and hex_dump shows bytes with their positions.",
      "print_string(bytes_to_hex(<<127, \"ELF\">>))  # 7f454c46\n",
      "hex_to_bytes hex_dump hex_to_string" },
    { "hex_to_bytes",
      "Makes a binary of a text with hex digits, two for each byte. Between the bytes there can be spaces, "
      "new lines or colons, so what other tools print can go in as it is.",
      "print_string(hex_to_bytes(\"68 69 21\"))  # hi!\n"
      "print(string_length(hex_to_bytes(\"00:ff\")))  # 2\n",
      "bytes_to_hex base64_to_bytes" },
    { "bytes_to_base64",
      "base64 writes bytes with only letters, digits, + and /, so that they survive in a mail or a web "
      "page. The new text is a third longer than the data. It hides nothing: anyone can turn it back.",
      "print_string(bytes_to_base64(\"hello\"))  # aGVsbG8=\n",
      "base64_to_bytes bytes_to_hex" },
    { "base64_to_bytes",
      "Makes a binary of a base64 text. Spaces and new lines in it are skipped, the = at the end can be "
      "missing, and - and _ are read as + and /, which web addresses can't have.",
      "print_string(base64_to_bytes(\"aGVsbG8=\"))  # hello\n",
      "bytes_to_base64 hex_to_bytes" },
    { "xor_bytes",
      "Mixes data with a key, bit by bit (^), and gives a new binary. The key is a text or binary, used "
      "again and again, or a number from 0 to 255. With the same key a second time, the data is back.\n"
      "Malware often hides its texts and addresses this way, with a key of one byte. There are only 255 of "
      "those, so a loop tries them all.",
      "hidden = xor_bytes(\"http://bad.example\", 0x5a)\n"
      "for key in range(1, 256) do\n"
      "  open_text = xor_bytes(hidden, key)\n"
      "  if string_starts(open_text, \"http\") do: print(\"#{key}\" |> string_to_integer)  # 90\n"
      "  free(open_text)\n"
      "end\n",
      "entropy ^ find_pattern" },
    { "memory_regions",
      "How a running program uses its memory: a list of maps, one for each piece. \"address\" and \"length\" "
      "say where, \"rights\" is made of r, w and x (read, write, run), \"path\" is the file it came from, or \"\""
      " for memory of its own, and \"offset\" the place in that file. Without a value it's about this program"
      " itself.\n"
      "A piece with both w and x, or with x and no path, holds code that was made while the program ran. In"
      " a language like this one that's normal. In an ordinary program it can be code that someone put "
      "there.",
      "mine = memory_regions()\n"
      "print(list_length(mine) > 5)         # 1\n"
      "print(string_length(map_get(list_get(mine, 0), \"rights\")) < 4)  # 1\n"
      "free_all(mine)\n",
      "read_memory process_list live_function" },
    { "read_memory",
      "Copies bytes out of a running program, into a new binary. memory_regions says which addresses there "
      "are. What the program does isn't changed or stopped, so the bytes can change while you read. If its "
      "memory ends earlier, the binary is shorter.\n"
      "Linux decides who may do this: mostly only root, or the program itself. Only do it with programs of "
      "your own, or with permission.",
      "secret = \"find me\"\n"
      "me = map_get(process_info(), \"pid\")\n"
      "print_string(read_memory(me, secret, 7))  # find me\n",
      "memory_regions live_function process_info find_texts" },
    { "network_connections",
      "The network connections of this computer, and the ports that are open: a list of maps. \"protocol\" is"
      " \"tcp\", \"tcp6\", \"udp\" or \"udp6\"; \"address\" and \"port\" are on this side, \"remote_address\" and "
      "\"remote_port\" on the other. \"state\" is \"listening\", \"connected\", \"open\" (udp) and so on.\n"
      "\"user\" is whose it is, and \"pid\" the program, for process_info. \"pid\" is 0 for programs of other "
      "users, unless you're root. Android shows this list to nobody.",
      "server = tcp_listen(\"127.0.0.1\", 48213)\n"
      "for c in network_connections() do\n"
      "  if map_get(c, \"port\") == 48213 do: print_string(map_get(c, \"state\"))  # listening\n"
      "end\n"
      "tcp_close(server)\n",
      "process_info tcp_connect process_list" },
    { "time_from",
      "Every system counts time in its own way. This turns such a number into seconds since the start of "
      "1970 (UTC), which time() and format_time use. The second value says whose it is:\n"
      "\"windows\" (files, events and the registry: steps of 100 nanoseconds since 1601), \"chrome\" "
      "(microseconds since 1601), \"firefox\" (microseconds since 1970), \"apple\" (seconds since 2001), \"mac\" "
      "(old Macs: seconds since 1904), \"dos\" (USB sticks with FAT, and zip files: the date in the upper 16 "
      "bits, the time in the lower), \"milliseconds\" (JavaScript, Android) and \"nanoseconds\".\n"
      "What is smaller than a second is left out. \"dos\" and \"mac\" times are in the time zone of the "
      "computer that wrote them, and nothing in them says which one that was.",
      "print_string(format_time_utc(time_from(132223104000000000, \"windows\")))  # 2020-01-01 00:00:00\n"
      "print(time_from(5000, \"milliseconds\"))  # 5\n",
      "format_time_utc file_info time" },
    { "format_time_utc",
      "format_time shows a moment as the clocks here do. This one shows it in UTC, which is the same all "
      "over the world and has no summer time. Use it in logs and reports, and when you put files from "
      "several computers in order. The second value is a format, as for format_time.",
      "print_string(format_time_utc(0))      # 1970-01-01 00:00:00\n"
      "print_string(format_time_utc(86399, \"%H:%M\"))  # 23:59\n",
      "format_time time_from time" },
    { "elf_info",
      "What kind of file a program, a library or a .o file is, as a new map. It takes the path, or a binary with the "
      "whole file in it. Nothing in the file is run.\n"
      "\"kind\" is \"program\", \"library\", \"object\" (a .o file) or \"core\". \"processor\" is named as disassemble "
      "names it, \"bits\" is 32 or 64, and \"byte_order\" \"little\" or \"big\". \"entry\" is the address where it "
      "starts, \"interpreter\" the program that loads it, and \"libraries\" a list of the libraries it uses.\n"
      "\"sections\" is a list of maps with \"name\", \"address\", \"offset\" (where it is in the file), \"size\" and "
      "\"flags\" (r, w and x: read, write, run). \"segments\" says what's loaded into memory, in the same way.\n"
      ":elf FILE shows it at the prompt.",
      "info = elf_info(\"/proc/self/exe\")   # (/proc/self/exe is the program that runs: edit itself)\n"
      "print_string(map_get(info, \"kind\"))  # program\n"
      "print(map_get(info, \"bits\"))        # 64\n"
      "free_all(info)\n",
      "elf elf_symbols elf_function map_file" },
    { "elf_symbols",
      "The names in a program, a library or a .o file: its functions and variables, as a list of maps. It takes the "
      "path, or a binary with the whole file in it.\n"
      "Each has \"name\", \"address\", \"size\" in bytes, and \"kind\": \"function\", \"object\" (a variable) or "
      "\"other\". \"imported\" is 1 for a name that comes from a library. Its address is then the small jump "
      "that calls of it go through, or 0.\n"
      "They're in the order of their addresses, the imported ones last. If strip took the names out of a program, only those that it "
      "shares with libraries are left.",
      "count = 0\n"
      "for s in elf_symbols(\"/proc/self/exe\") do\n"
      "  if string_equal(map_get(s, \"name\"), \"main\") do: count += 1\n"
      "end\n"
      "print(count)                        # 1\n",
      "elf elf_info elf_function" },
    { "elf_function",
      "The machine code of one function in a program, a library or a .o file, as a new map. It takes the path (or a "
      "binary with the whole file in it), and the name of the function or an address.\n"
      "\"code\" is a binary, for disassemble, instructions and code_blocks. They also need \"processor\" and "
      "\"address\". \"size\" is its length in bytes, and \"offset\" where it starts in the file: change the "
      "bytes there in a copy of the file, and you have a changed program. 12_elf_tools.edit does that.\n"
      "It stops with an error if the function isn't in the file, comes from a library, or has no name any more.",
      "f = elf_function(\"/proc/self/exe\", \"main\")\n"
      "code = map_get(f, \"code\")\n"
      "print(string_length(code) == map_get(f, \"size\"))   # 1\n"
      "all = instructions(code, map_get(f, \"processor\"), map_get(f, \"address\"))\n"
      "print(list_length(all) > 10)        # 1\n",
      "elf elf_symbols disassemble code_blocks" },
    { "live_function",
      "Where a function of a program that's already running sits in its memory right now, as a new map. It takes the "
      "program's process id (its pid), the path of the file it runs, and a function name or an address. The address is "
      "different each time a program starts; this reads /proc/PID/maps and the file to work out this run's.\n"
      "The map has \"address\" (where it is in that program now), \"size\", \"offset\" (where it is in the file), "
      "\"processor\", \"name\" and \"pid\". Read or change the code with open on /proc/PID/mem, then seek and read or "
      "write, the way a debugger does. 13_live_patch.edit shows it.\n"
      "It has to be the same user as the program (or root), and on some systems /proc/sys/kernel/yama/ptrace_scope set "
      "to 0. Do it to your own programs, or ones you have permission to change: a wrong byte can crash the program.",
      "me = process_info()\n"
      "here = live_function(map_get(me, \"pid\"), \"/proc/self/exe\", \"rt_builtin_maximum\")   # (a function of edit itself)\n"
      "print(map_get(here, \"address\") > 0)   # 1\n"
      "free_all(me)\n"
      "free_all(here)\n",
      "elf_function process_info disassemble patch_hex" },
    { "find_texts",
      "Looks for readable texts in a binary, as the command strings does: every run of 4 or more letters, "
      "digits, signs and spaces. The second argument is another shortest length. It gives a map from the "
      "position to the text; add the address of the first byte to know where it is in its own machine.\n"
      "Names, messages and versions in a program are often the quickest way to see what it does, and which "
      "code uses them.",
      "rom = <<1, 2, \"PRESS START\", 0, 9, \"ok\", 0>>\n"
      "for position, text in find_texts(rom) do\n"
      "  print_string(\"#{position}: #{text}\")   # 2: PRESS START\n"
      "end\n"
      "print_value(find_texts(rom, 2))     # %{2 => \"PRESS START\", 15 => \"ok\"}\n",
      "instructions disassemble string_find hex_dump" },
    { NULL, NULL, NULL, NULL },
};
