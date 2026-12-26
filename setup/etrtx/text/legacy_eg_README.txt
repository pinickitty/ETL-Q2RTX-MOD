legacy_eg/ - the eG mod's folder (online play)

Empty on purpose. When you join an eG server with play_online.sh, ET downloads the server's eG pack into
etlengine/etlhome/legacy_eg/ and the path tracer draws its models from there (fs_et_home_mod 1). So you always play
the exact pack the server runs.

For a local eG game (your own listen server) put eG's release pack and its server module here:
  legacy_eg/legacy_v2.86.2_eG_v<version>.pk3
  legacy_eg/qagame.mp.x86_64.so
and start with:  ./play.sh <map> +set etl_fs_game legacy_eg
Keep exactly ONE eG pack here, the same file as the server you join (an older pack here can draw old models).
