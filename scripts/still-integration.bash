# Source this from an interactive Git Bash startup file to enable Still integration manually.
[[ $- == *i* && ${TERM_PROGRAM-} == Still ]] || return

if [[ -n ${STILL_SHELL_INTEGRATION-} ]]; then
    # Git Bash starts in POSIX mode to load ENV. Restore login startup behavior.
    unset STILL_SHELL_INTEGRATION ENV
    if [[ ${STILL_BASH_PREVIOUS_ENV+x} ]]; then
        export ENV=$STILL_BASH_PREVIOUS_ENV
    fi
    unset STILL_BASH_PREVIOUS_ENV
    set +o posix
    shopt -u inherit_errexit
    [[ ! -r /etc/profile ]] || source /etc/profile
    for __still_login_file in "$HOME/.bash_profile" "$HOME/.bash_login" "$HOME/.profile"; do
        if [[ -r $__still_login_file ]]; then
            source "$__still_login_file"
            break
        fi
    done
    unset __still_login_file
fi

[[ ! ${__still_integration_loaded-} ]] || return

# Preserve startup files that make a prompt variable read-only or use a special type.
__still_prompt_decl=$(declare -p PROMPT_COMMAND 2>/dev/null) || __still_prompt_decl=
__still_ps0_decl=$(declare -p PS0 2>/dev/null) || __still_ps0_decl=
__still_ps1_decl=$(declare -p PS1 2>/dev/null) || __still_ps1_decl=
if [[ ( -n $__still_prompt_decl && ! $__still_prompt_decl =~ ^declare\ -[-ax]+\  ) ||
      ( -n $__still_ps0_decl && ! $__still_ps0_decl =~ ^declare\ -[-x]+\  ) ||
      ( -n $__still_ps1_decl && ! $__still_ps1_decl =~ ^declare\ -[-x]+\  ) ]]; then
    unset __still_prompt_decl __still_ps0_decl __still_ps1_decl STILL_SHELL_INTEGRATION_CURSOR
    return 0
fi
__still_integration_loaded=1
__still_command_start=$'\e]133;C\a'
__still_prompt_cursor=
if [[ ${STILL_SHELL_INTEGRATION_CURSOR-} != off ]]; then
    __still_command_start+=$'\e[0 q'
    __still_prompt_cursor='\[\e[5 q\]'
fi
unset STILL_SHELL_INTEGRATION_CURSOR

__still_save_status() {
    __still_status=$?
    return "$__still_status"
}

__still_prompt() {
    local path byte i LC_ALL=C
    if [[ ${__still_running-} ]]; then
        printf '\e]133;D;%d\a' "$__still_status"
        unset __still_running
    fi
    if [[ $PWD != "${__still_last_pwd-}" ]]; then
        path=$(cygpath -am -C UTF8 -- "$PWD")
        if [[ $path == [a-zA-Z]:/* ]]; then
            printf '\e]7;file:///'
            for ((i = 0; i < ${#path}; ++i)); do
                byte=${path:i:1}
                case $byte in
                    [a-zA-Z0-9._~/:-]) printf '%s' "$byte" ;;
                    *) printf '%%%02X' "'$byte" ;;
                esac
            done
            printf '\a'
        fi
        __still_last_pwd=$PWD
    fi
    printf '\e]133;P;k=i\a'
    local suffix='\[\e]133;B\a\]'"$__still_prompt_cursor"
    [[ ${PS1-} == *"$suffix" ]] || PS1+=$suffix
    local before_command='${__still_running:=$__still_command_start}'
    [[ ${PS0-} == *"$before_command" ]] || PS0+=$before_command
    return "$__still_status"
}

if [[ $__still_prompt_decl =~ ^declare\ -[-ax]*a[-ax]*\  ]]; then
    PROMPT_COMMAND=(__still_save_status "${PROMPT_COMMAND[@]}" __still_prompt)
else
    PROMPT_COMMAND=$'__still_save_status\n'"${PROMPT_COMMAND-}"$'\n__still_prompt'
fi
unset __still_prompt_decl __still_ps0_decl __still_ps1_decl
