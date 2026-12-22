def can_build(env, platform):
    # The server lives in the editor and its counterpart in debug builds of the game.
    return env.debug_features


def configure(env):
    pass
