# splash for zsh. Source this at the end of ~/.zshrc, after compinit and any
# plugin that binds Tab. Needs the splash program on your PATH.

if [[ -z $SPLASH_NATIVE ]]; then
  if [[ -z $_splash_fallback ]]; then
    # Remember what Tab did before, and use it whenever splash has nothing to say.
    _splash_fallback=${${(z)$(bindkey '^I')}[2]}
    [[ -z $_splash_fallback || $_splash_fallback == undefined-key || $_splash_fallback == _splash_tab ]] &&
      _splash_fallback=expand-or-complete
  fi

  _splash_stop() {
    [[ -n $_splash_in ]] && exec {_splash_in}>&- 2>/dev/null
    [[ -n $_splash_out ]] && exec {_splash_out}<&- 2>/dev/null
    unset _splash_in _splash_out
  }

  _splash_start() {
    emulate -L zsh
    setopt no_monitor no_notify
    _splash_stop
    coproc command splash --serve 2>/dev/null
    exec {_splash_in}>&p {_splash_out}<&p
    disown 2>/dev/null
    coproc :
    disown 2>/dev/null
  }

  _splash_esc() {
    REPLY=${1//\\/\\\\}
    REPLY=${REPLY//$'\t'/\\t}
    REPLY=${REPLY//$'\n'/\\n}
    REPLY=${REPLY//$'\r'/\\r}
  }

  _splash_unesc() {
    local s=$1 out='' i=1 n=${#1} c
    if [[ $s != *\\* ]]; then REPLY=$s; return; fi
    while (( i <= n )); do
      c=${s[i]}
      if [[ $c == '\' && i < n ]]; then
        (( i++ ))
        case ${s[i]} in
          t) out+=$'\t' ;;
          n) out+=$'\n' ;;
          r) out+=$'\r' ;;
          *) out+=${s[i]} ;;
        esac
      else
        out+=$c
      fi
      (( i++ ))
    done
    REPLY=$out
  }

  _splash_expand_alias() {
    emulate -L zsh
    local buf=$1 pre='' tail=$1 ws cmd rest exp match mbegin mend
    _splash_afrom='' _splash_ato=''
    if [[ $buf =~ '^(.*[;|&(`'$'\n''])(.*)$' ]]; then
      pre=$match[1] tail=$match[2]
    fi
    if [[ $tail =~ '^([[:blank:]]*)([^[:blank:]]+)([[:blank:]].*)$' ]]; then
      ws=$match[1] cmd=$match[2] rest=$match[3]
      if [[ -n ${aliases[$cmd]} ]]; then
        exp=${aliases[$cmd]}
        exp=${exp/#\~\//$HOME/}
        _splash_afrom="${pre}${ws}${exp}"
        _splash_ato="${pre}${ws}${cmd}"
        REPLY="${_splash_afrom}${rest}"
        return
      fi
    fi
    REPLY=$buf
  }

  _splash_tab() {
    emulate -L zsh
    local saved_alrm=${functions[TRAPALRM]-}
    [[ -n $saved_alrm ]] && TRAPALRM() { : }
    local saved=$LBUFFER text again=0 code REPLY
    local e_pwd e_path e_left e_right try _splash_afrom _splash_ato
    {
      while true; do
        _splash_expand_alias "$LBUFFER"
        _splash_esc "$REPLY"; e_left=$REPLY
        _splash_esc "$PWD"; e_pwd=$REPLY
        _splash_esc "$PATH"; e_path=$REPLY
        _splash_esc "$RBUFFER"; e_right=$REPLY
        code=2 text=''
        for try in 1 2; do
          [[ -n $_splash_in ]] || _splash_start
          if print -r -u $_splash_in -- "${e_pwd}	${e_path}	${again}	${e_left}	${e_right}" 2>/dev/null &&
             IFS=$'\t' read -r -u $_splash_out code text; then
            break
          fi
          _splash_stop
          code=2 text=''
        done
        _splash_unesc "$text"; text=$REPLY
        if [[ -n $_splash_afrom && $text == "${_splash_afrom}"* ]]; then
          text="${_splash_ato}${text#${_splash_afrom}}"
        fi
        case $code in
          0) LBUFFER=$text; break ;;
          1) LBUFFER=$saved; break ;;
          3) zle -M -- "$text"; break ;;
          4) LBUFFER=$text; again=1; zle -R ;;
          5) break ;;
          *) zle $_splash_fallback; return ;;
        esac
      done
    } always {
      [[ -n $saved_alrm ]] && functions[TRAPALRM]=$saved_alrm
    }
  }

  _splash_start
  zle -N _splash_tab
  bindkey '^I' _splash_tab
fi
