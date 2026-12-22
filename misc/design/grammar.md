# 3. Grammar sketch (with the recommendations applied)

FIRST sets are shown where they decide anything. `TYPESTART` = `{TYPENAME, TYPEOF,
builtin-type keywords, '*', '[', '{'}`.

```
module        -> { import } { toplevel_stat } EOS
import        -> IMPORT STRING [AS NAME] NEWLINE

toplevel_stat -> funcdef
               | ON receiver ( DEF methodsig suite | FOREIGN funcsig NEWLINE )   # D22
               | STRUCT TYPENAME [ typeparams ] ':' INDENT field { field } DEDENT
               | FOREIGN funcsig NEWLINE
               | simple_stat end                 # global decls / `X = const`

funcdef       -> DEF funcsig ':' suite
funcsig       -> [ typespec ] NAME '(' [ param { ',' param } ] ')'
                 # [typespec] is decided by TYPESTART vs NAME: LL(1) via D4
methodsig     -> [ typespec ] ( NAME | PROTOCOL ) '(' [ param { ',' param } ] ')'
param         -> typespec NAME | NAME            # bare NAME: `self` only
field         -> typespec NAME [ '=' expr ] end

suite         -> INDENT { stat } DEDENT
               | simple_stat end                 # D3a one-liner

stat          -> IF expr ':' suite { ELIF expr ':' suite } [ ELSE ':' suite ]
               | FOR [ for_header ] ':' suite    # no header: forever
               | WITH expr [ AS NAME ] ':' suite
               | funcdef
               | simple_stat end

for_header    -> '*' targets IN expr             # by pointer, through $iterptr
               | targets IN expr
               | expr                            # loops while expr is true
targets       -> NAME { ',' NAME }               # at most 8; a NAME-led expr
                                                 #   is targets if IN or ',' follows

simple_stat   -> RETURN [ expr ]                 # expr absent iff t in {NEWLINE,DEDENT,EOS}
               | BREAK | CONTINUE | PASS
               | PRINT expr | CHECK expr
               | GLOBAL NAME { ',' NAME }
               | decl_or_expr_stat

decl_or_expr_stat
               -> TYPESTART-led:  typespec NAME [ '=' expr ]       # D5
                | NAME/TYPENAME-led: primary_chain
                     ( NAME [ '=' expr ]        # chain was VTYPE → decl
                     | '=' expr | AUGOP expr    # chain was lvalue
                     | <nothing> )              # chain was a call

end           -> NEWLINE | <peek DEDENT> | <peek EOS>

typespec      -> '*' typespec
               | '[' expr ']' typespec          # [N]T array
               | BUILTIN_TYPE
               | TYPENAME [ typeargs ] | NAME '.' TYPENAME [ typeargs ]
               | TYPEOF '(' expr ')'
typeargs      -> '{' typespec { ',' typespec } '}' # D21
typeparams    -> '{' TYPEPARAM { ',' TYPEPARAM } '}'

expr          -> subexpr(-1)                    # Lua 4 precedence climbing, D8
primary       -> NUMBER | string | TRUE | FALSE | NULL
               | NAME | TYPENAME                # TYPENAME '(' → compound literal
               | '(' expr ')'
               | '[' list_or_compr ']'          # D10; list form allows trailing ',' (D19a)
               | '{' [ expr ':' expr { ',' expr ':' expr } [','] ] '}'   # trailing ',' ok (D19a)
               | (SIZEOF|ALIGNOF) '(' typespec_or_expr ')' # D7 first-token rule
               | OFFSETOF '(' typespec ',' NAME ')'
               | CAST typespec '(' expr ')'       # D7
string        -> STRING
               | STRING_BEGIN expr { STRING_MID expr } STRING_END   # D35 $name, ${ }
postfix       -> { '.' NAME | '.' PROTOCOL | '.' TYPENAME | '[' slice_or_index ']'
                 | '(' args ')' | typeargs }    # typeargs only after a type (D21)
args          -> [ arg { ',' arg } ]
arg           -> '.' NAME '=' expr | expr       # designator, D9
```

`PROTOCOL` is `$` followed by a protocol method's word or operator, as one
token from a closed set (`$next`, `$==`, `$[]`, D44). It's only a method's
name, so it's never a function, local, parameter, or field.
