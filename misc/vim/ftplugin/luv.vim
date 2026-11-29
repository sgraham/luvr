setlocal commentstring=#\ %s
"setlocal iskeyword+=?,!,@-@,#
setlocal tabstop=4
setlocal softtabstop=4
setlocal shiftwidth=4
setlocal shiftround
setlocal colorcolumn=100
setlocal tw=100
setlocal expandtab
setlocal ff=unix
setlocal encoding=utf-8
" Import paths are relative to the importing file and leave out the extension,
" so gf and [i find modules through '.' in the default 'path'.
setlocal suffixesadd=.luv
setlocal include=^\\s*import\\s*\"
