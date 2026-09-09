-- conatins all exec once commands

hl.on("hyprland.start", function ()
    hl.exec_cmd("foot")
    hl.exec_cmd("swaybg -i ~/photos/wallpaper.jpg -m fill")
end)