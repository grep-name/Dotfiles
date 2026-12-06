if status is-interactive
    set fish_greeting

    # starship prompt with a transient (collapsed) prompt for past commands
    function starship_transient_prompt_func
        starship module character
    end
    if test "$TERM" != "linux"
        starship init fish | source
        enable_transience
        alias ls 'eza --icons=auto'
    end

    alias clear "printf '\033[2J\033[3J\033[1;1H'"
    alias pamcan pacman
end
