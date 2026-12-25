package dev.luciora.client.world;

import java.util.ArrayDeque;

public final class DrawPolicy {
    public static final int LIT = 0;
    public static final int VFX = 1;
    public static final int UI = 2;
    public static final int VIEW_MODEL = 3;
    public static final int GUI = 4;
    public static final int STABLE = 0;
    public static final int REACTIVE = 1;
    public static final int POST = 2;
    public static final int GLINT = 2;
    public static final int DISSOLVE = 4;

    public enum Scope {
        SCREEN,
        WORLD,
        TERRAIN,
        OUTLINE,
        SEE_THROUGH,
        ALWAYS_ON_TOP,
        HAND;

        public int domain(boolean managed) {
            return switch (this) {
                case WORLD -> managed ? LIT : VFX;
                case OUTLINE, SEE_THROUGH, ALWAYS_ON_TOP -> UI;
                case HAND -> VIEW_MODEL;
                case TERRAIN -> VFX;
                case SCREEN -> GUI;
            };
        }

        public int temporal(int flags) {
            if ((flags & GLINT) != 0) {
                return REACTIVE;
            }
            return switch (this) {
                case SEE_THROUGH, ALWAYS_ON_TOP, HAND, SCREEN -> POST;
                default -> REACTIVE;
            };
        }
    }

    private final ArrayDeque<Scope> scopes = new ArrayDeque<>();

    public Scope current() {
        return scopes.isEmpty() ? Scope.SCREEN : scopes.peek();
    }

    public void push(Scope scope) {
        scopes.push(scope);
    }

    public void pop() {
        scopes.pop();
    }

    public boolean accepts(int stage, boolean vanilla, boolean subpassInput) {
        return accepts(stage, vanilla, subpassInput, false);
    }

    boolean accepts(int stage, boolean vanilla, boolean subpassInput, boolean external) {
        return current() != Scope.SCREEN && (current() != Scope.TERRAIN || external) && (stage == 0 || stage == 1 || stage > 1 && !vanilla && subpassInput);
    }
}
