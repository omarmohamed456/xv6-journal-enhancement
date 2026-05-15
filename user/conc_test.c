#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"

int main()
{
  for(int i = 0; i < 5; i++){
    int pid = fork();

    if(pid == 0){
      for(int j = 0; j < 10; j++){
        printf("child %d: %d\n", i, j);
      }
      exit(0);
    }
  }

  for(int i = 0; i < 5; i++)
    wait(0);

  printf("done\n");
  exit(0);
}
