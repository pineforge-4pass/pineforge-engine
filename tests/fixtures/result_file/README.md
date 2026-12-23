# Small result files and the values in them

The tests of the readers in Python and in C read these files. Each `.pfr` is a whole result file, and the `.json` with
the same name says what a reader has to find in it. All of it is made up: no run, no market and no price stands behind
it. The bytes are fixed; a reader that wants other values here is wrong.

| File | What it is for |
| --- | --- |
| `nothing.pfr` | the shortest file: a head and an end, for a run without a bar and without a trade |
| `small.pfr` | three points of the account curve and two trades, the second still open; its run id and one remark have a quotation mark, a line break, a control character and a letter outside of ASCII |
| `blocks.pfr` | tables that need more than one block: 5,000 points in two, 1,200 trades in three; most of the equity stands there as a sum with the open profit |
| `whole.pfr` | all seven tables of a run, their blocks mixed; behind the first end the printed report and a second end |
| `edges.pfr` | every encoding at least once, also where another one would be shorter; the smallest and the largest numbers, a negative zero, a text of 70,000 letters, and a row of constants without any column |
| `later.pfr` | a file from a version that doesn't exist yet: one more table, three kinds of blocks and one key of the head that today's readers pass over |
| `study.warm` | a study file of the optimizer: two blocks of trials with a state of the sampler between them |

In the `.json` of a result file, `tables` has for each table its rows, and each row has its values in the order of the
head's columns. A double is written as a hexadecimal text (`float.hex` in Python), so that no digit is lost, and
`null` stands for a missing value. `report` is the text of the printed report or `null`, `unknown` names the kind of
each block that a reader passes over, and `run_id` and `origin` are those of the head. `study.json` has the trials by
column, the number of trials in each block and the texts of the state blocks.
