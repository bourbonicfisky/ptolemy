// Ordinary OpenGL calls only. Three independently cleared scenes.
static void shape(unsigned scene) {
    if (scene == 0) {
        static const GLfloat xyz[][3] = {
            {0,1.65,0}, {0,-1.65,0}, {-1.4,0,0}, {0,0,1.4}, {1.4,0,0}, {0,0,-1.4}
        };
        static const GLfloat rgb[][3] = {
            {1,.95,.48}, {.3,.15,1}, {1,.1,.38}, {.1,.95,.82}, {.03,.4,1}, {.8,.1,1}
        };
        glBegin(GL_TRIANGLES);
        for (int side = 0; side < 4; ++side) {
            int a = 2 + side, b = 2 + (side + 1) % 4;
            int indices[6] = {0,a,b,1,b,a};
            for (int i = 0; i < 6; ++i) {
                int v = indices[i];
                glColor3f(rgb[v][0], rgb[v][1], rgb[v][2]);
                glVertex3f(xyz[v][0], xyz[v][1], xyz[v][2]);
            }
        }
    } else if (scene == 1) {
        glBegin(GL_TRIANGLE_FAN);
        glColor3f(1,1,1);
        glVertex2f(0,0);
        for (int i = 0; i <= 12; ++i) {
            float angle = (i % 12) * 0.52359878f;
            float radius = i % 2 ? .86f : 1.8f;
            glColor3f(.5f+.5f*cosf(angle), .5f+.5f*sinf(angle), .85f);
            glVertex2f(radius*cosf(angle), radius*sinf(angle));
        }
    } else {
        glBegin(GL_TRIANGLE_STRIP);
        for (int i = 0; i <= 6; ++i) {
            float x = (i-3)*.55f, y = .5f*sinf(3*x);
            glColor3f(1, .22f+.1f*i, .18f);
            glVertex3f(x,y+.6f,.1f);
            glColor3f(.2f, .9f-.1f*i, 1);
            glVertex3f(x,y-.6f,-.1f);
        }
    }
    glEnd();
}
