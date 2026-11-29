setlocal commentstring=#\ %s
"setlocal iskeyword+=?,!,@-@,#
setlocal tabstop=4
setlocal softtabstop=4
setlocal shiftwidth=4
setlocal shiftround
setlocal colorcolumn=100
setlocal expandtab
setlocal ff=unix
setlocal encoding=utf-8
" Import paths are relative to the importing file and leave out the extension,
" so gf and [i find modules through '.' in the default 'path'.
setlocal suffixesadd=.luv
setlocal include=^\\s*import\\s*\"
" gq indents the continuation lines of a '- ' list item in a comment under its
" text, which is also how makedoc reads list items. '#-' is listed first so
" that it's kept as the leader of a hidden line.
setlocal comments=b:#-,b:#
setlocal formatoptions+=nq
setlocal formatlistpat=^\\s*-\\s\\+
" Comment prose wraps narrower than code, so 'textwidth' follows the line the
" cursor is on. A trailing comment after code uses the code width.
function! s:LuvTextWidth()
  let &l:textwidth = getline('.') =~# '^\s*#' ? 80 : 100
endfunction
augroup luv_textwidth
  autocmd! * <buffer>
  autocmd CursorMoved,CursorMovedI,BufEnter <buffer> call s:LuvTextWidth()
augroup END
call s:LuvTextWidth()
