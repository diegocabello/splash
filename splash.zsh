# splash for zsh. Source this at the end of ~/.zshrc, after compinit and any
# plugin that binds Tab. Needs the splash program on your PATH.

if [[ -z $SPLASH_NATIVE ]]; then
  if [[ -z $_splash_fallback ]]; then
    # Remember what Tab did before, and use it whenever splash has nothing to say.
    _splash_fallback=${${(z)$(bindkey '^I')}[2]}
    [[ -z $_splash_fallback || $_splash_fallback == undefined-key || $_splash_fallback == _splash_tab ]] &&
      _splash_fallback=expand-or-complete
  fi

  _splash_tab() {
    emulate -L zsh
    local saved_alrm=${functions[TRAPALRM]-}
    [[ -n $saved_alrm ]] && TRAPALRM() { : }
    local saved=$LBUFFER text again code
    {
      while true; do
        text=$(command splash $again -- "$LBUFFER" "$RBUFFER" 2>/dev/null)
        code=$?
        case $code in
          0) LBUFFER=$text; break ;;
          1) LBUFFER=$saved; break ;;
          3) zle -M -- "$text"; break ;;
          4) LBUFFER=$text; again=--again; zle -R ;;
          5) break ;;
          *) zle $_splash_fallback; return ;;
        esac
      done
    } always {
      [[ -n $saved_alrm ]] && functions[TRAPALRM]=$saved_alrm
    }
  }
  zle -N _splash_tab
  bindkey '^I' _splash_tab
fi
